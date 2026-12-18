// SPDX-License-Identifier: MIT
#include "CEMipGen.h"

#include "CEWorld/CEWorldLog.h"
#include "Async/ParallelFor.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Paths.h"

#include <atomic>

#if CE_WITH_ISPC_TEXCOMP
THIRD_PARTY_INCLUDES_START
#include "ispc_texcomp.h"
THIRD_PARTY_INCLUDES_END
#endif

namespace
{
	// BC7 partition sets (the D3D11 BC6H/BC7 tables): pixel i of a 2-subset partition is in subset 1 when bit i is set.
	constexpr uint16 Partitions2[64] = {
		0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80, 0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8, 0xFF00, 0xFFF0, 0xF000,
		0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310, 0x3100, 0x8CCE, 0x088C, 0x3110, 0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C,
		0xAAAA, 0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696, 0xA55A, 0x73CE, 0x13C8, 0x324C, 0x3BDC, 0x6996, 0xC33C, 0x9966, 0x0660,
		0x0272, 0x04E4, 0x4E40, 0x2720, 0xC936, 0x936C, 0x39C6, 0x639C, 0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22 };

	constexpr uint8 Partitions3[64][16] = {
		{0,0,1,1,0,0,1,1,0,2,2,1,2,2,2,2}, {0,0,0,1,0,0,1,1,2,2,1,1,2,2,2,1}, {0,0,0,0,2,0,0,1,2,2,1,1,2,2,1,1}, {0,2,2,2,0,0,2,2,0,0,1,1,0,1,1,1},
		{0,0,0,0,0,0,0,0,1,1,2,2,1,1,2,2}, {0,0,1,1,0,0,1,1,0,0,2,2,0,0,2,2}, {0,0,2,2,0,0,2,2,1,1,1,1,1,1,1,1}, {0,0,1,1,0,0,1,1,2,2,1,1,2,2,1,1},
		{0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2}, {0,0,0,0,1,1,1,1,1,1,1,1,2,2,2,2}, {0,0,0,0,1,1,1,1,2,2,2,2,2,2,2,2}, {0,0,1,2,0,0,1,2,0,0,1,2,0,0,1,2},
		{0,1,1,2,0,1,1,2,0,1,1,2,0,1,1,2}, {0,1,2,2,0,1,2,2,0,1,2,2,0,1,2,2}, {0,0,1,1,0,1,1,2,1,1,2,2,1,2,2,2}, {0,0,1,1,2,0,0,1,2,2,0,0,2,2,2,0},
		{0,0,0,1,0,0,1,1,0,1,1,2,1,1,2,2}, {0,1,1,1,0,0,1,1,2,0,0,1,2,2,0,0}, {0,0,0,0,1,1,2,2,1,1,2,2,1,1,2,2}, {0,0,2,2,0,0,2,2,0,0,2,2,1,1,1,1},
		{0,1,1,1,0,1,1,1,0,2,2,2,0,2,2,2}, {0,0,0,1,0,0,0,1,2,2,2,1,2,2,2,1}, {0,0,0,0,0,0,1,1,0,1,2,2,0,1,2,2}, {0,0,0,0,1,1,0,0,2,2,1,0,2,2,1,0},
		{0,1,2,2,0,1,2,2,0,0,1,1,0,0,0,0}, {0,0,1,2,0,0,1,2,1,1,2,2,2,2,2,2}, {0,1,1,0,1,2,2,1,1,2,2,1,0,1,1,0}, {0,0,0,0,0,1,1,0,1,2,2,1,1,2,2,1},
		{0,0,2,2,1,1,0,2,1,1,0,2,0,0,2,2}, {0,1,1,0,0,1,1,0,2,0,0,2,2,2,2,2}, {0,0,1,1,0,1,2,2,0,1,2,2,0,0,1,1}, {0,0,0,0,2,0,0,0,2,2,1,1,2,2,2,1},
		{0,0,0,0,0,0,0,2,1,1,2,2,1,2,2,2}, {0,2,2,2,0,0,2,2,0,0,1,2,0,0,1,1}, {0,0,1,1,0,0,1,2,0,0,2,2,0,2,2,2}, {0,1,2,0,0,1,2,0,0,1,2,0,0,1,2,0},
		{0,0,0,0,1,1,1,1,2,2,2,2,0,0,0,0}, {0,1,2,0,1,2,0,1,2,0,1,2,0,1,2,0}, {0,1,2,0,2,0,1,2,1,2,0,1,0,1,2,0}, {0,0,1,1,2,2,0,0,1,1,2,2,0,0,1,1},
		{0,0,1,1,1,1,2,2,2,2,0,0,0,0,1,1}, {0,1,0,1,0,1,0,1,2,2,2,2,2,2,2,2}, {0,0,0,0,0,0,0,0,2,1,2,1,2,1,2,1}, {0,0,2,2,1,1,2,2,0,0,2,2,1,1,2,2},
		{0,0,2,2,0,0,1,1,0,0,2,2,0,0,1,1}, {0,2,2,0,1,2,2,1,0,2,2,0,1,2,2,1}, {0,1,0,1,2,2,2,2,2,2,2,2,0,1,0,1}, {0,0,0,0,2,1,2,1,2,1,2,1,2,1,2,1},
		{0,1,0,1,0,1,0,1,0,1,0,1,2,2,2,2}, {0,2,2,2,0,1,1,1,0,2,2,2,0,1,1,1}, {0,0,0,2,1,1,1,2,0,0,0,2,1,1,1,2}, {0,0,0,0,2,1,1,2,2,1,1,2,2,1,1,2},
		{0,2,2,2,0,1,1,1,0,1,1,1,0,2,2,2}, {0,0,0,2,1,1,1,2,1,1,1,2,0,0,0,2}, {0,1,1,0,0,1,1,0,0,1,1,0,2,2,2,2}, {0,0,0,0,0,0,0,0,2,1,1,2,2,1,1,2},
		{0,1,1,0,0,1,1,0,2,2,2,2,2,2,2,2}, {0,0,2,2,0,0,1,1,0,0,1,1,0,0,2,2}, {0,0,2,2,1,1,2,2,1,1,2,2,0,0,2,2}, {0,0,0,0,0,0,0,0,0,0,0,0,2,1,1,2},
		{0,0,0,2,0,0,0,1,0,0,0,2,0,0,0,1}, {0,2,2,2,1,2,2,2,0,2,2,2,1,2,2,2}, {0,1,0,1,2,2,2,2,2,2,2,2,2,2,2,2}, {0,1,1,1,2,0,1,1,2,2,0,1,2,2,2,0} };

	// Anchor (fix-up) pixels: their index drops its top bit. Subset 0's is always pixel 0.
	constexpr uint8 Anchor2[64] = {
		15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15, 2, 8, 2, 2, 8, 8,15, 2, 8, 2, 2, 8, 8, 2, 2,
		15,15, 6, 8, 2, 8,15,15, 2, 8, 2, 2, 2,15,15, 6, 6, 2, 6, 8,15,15, 2, 2,15,15,15,15,15, 2, 2,15 };
	constexpr uint8 Anchor3A[64] = {
		 3, 3,15,15, 8, 3,15,15, 8, 8, 6, 6, 6, 5, 3, 3, 3, 3, 8,15, 3, 3, 6,10, 5, 8, 8, 6, 8, 5,15,15,
		 8,15, 3, 5, 6,10, 8,15,15, 3,15, 5,15,15,15,15, 3,15, 5, 5, 5, 8, 5,10, 5,10, 8,13,15,12, 3, 3 };
	constexpr uint8 Anchor3B[64] = {
		15, 8, 8, 3,15,15, 3, 8,15,15,15,15,15,15,15, 8,15, 8,15, 3,15, 8,15, 8, 3,15, 6,10,15,15,10, 8,
		15, 3,15,10,10, 8, 9,10, 6,15, 8,15, 3, 6, 6, 8,15, 3,15,15,15,15,15,15,15,15,15,15, 3,15,15, 8 };

	constexpr uint8 Weights2[4] = { 0, 21, 43, 64 };
	constexpr uint8 Weights3[8] = { 0, 9, 18, 27, 37, 46, 55, 64 };
	constexpr uint8 Weights4[16] = { 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };

	struct FBc7Mode
	{
		uint8 Subsets, PartitionBits, RotationBits, IndexSelBits, ColorBits, AlphaBits, EndpointPBits, SharedPBits, IndexBits, Index2Bits;
	};
	constexpr FBc7Mode Bc7Modes[8] = {
		{3, 4, 0, 0, 4, 0, 1, 0, 3, 0}, {2, 6, 0, 0, 6, 0, 0, 1, 3, 0}, {3, 6, 0, 0, 5, 0, 0, 0, 2, 0}, {2, 6, 0, 0, 7, 0, 1, 0, 2, 0},
		{1, 0, 2, 1, 5, 6, 0, 0, 2, 3}, {1, 0, 2, 0, 7, 8, 0, 0, 2, 2}, {1, 0, 0, 0, 7, 7, 1, 0, 4, 0}, {2, 6, 0, 0, 5, 5, 1, 0, 2, 0} };

	/** A 128-bit block read least significant bit first. */
	struct FBlockBits
	{
		uint64 Lo, Hi;
		int32 Pos = 0;
		explicit FBlockBits(const uint8* B) { FMemory::Memcpy(&Lo, B, 8); FMemory::Memcpy(&Hi, B + 8, 8); }
		uint32 Get(int32 N)
		{
			if (N == 0) return 0;
			uint64 V = Pos >= 64 ? Hi >> (Pos - 64) : (Pos == 0 ? Lo : (Lo >> Pos) | (Hi << (64 - Pos)));
			Pos += N;
			return uint32(V & ((uint64(1) << N) - 1));
		}
	};

	int32 ExpandBits(int32 V, int32 N) { if (N >= 8) return V; V <<= 8 - N; return V | (V >> N); }
	uint8 Interpolate(int32 A, int32 B, int32 Index, int32 Bits)
	{
		const int32 W = Bits == 2 ? Weights2[Index] : (Bits == 3 ? Weights3[Index] : Weights4[Index]);
		return uint8(((64 - W) * A + W * B + 32) >> 6);
	}

	void DecodeBc7(const uint8* Block, uint8 Out[16][4])
	{
		FBlockBits Bits(Block);
		int32 Mode = 0;
		while (Mode < 8 && Bits.Get(1) == 0) ++Mode;
		if (Mode == 8)
		{
			FMemory::Memzero(Out, 64); // reserved mode: transparent black, as the spec has it
			return;
		}
		const FBc7Mode& M = Bc7Modes[Mode];
		const int32 Partition = Bits.Get(M.PartitionBits);
		const int32 Rotation = Bits.Get(M.RotationBits);
		const int32 IndexSel = Bits.Get(M.IndexSelBits);
		const int32 Endpoints = M.Subsets * 2;
		int32 E[6][4];
		for (int32 C = 0; C < 3; ++C) for (int32 I = 0; I < Endpoints; ++I) E[I][C] = Bits.Get(M.ColorBits);
		for (int32 I = 0; I < Endpoints; ++I) E[I][3] = M.AlphaBits ? int32(Bits.Get(M.AlphaBits)) : 255;
		int32 ColorBits = M.ColorBits, AlphaBits = M.AlphaBits;
		if (M.EndpointPBits || M.SharedPBits)
		{
			int32 P[6];
			if (M.EndpointPBits) for (int32 I = 0; I < Endpoints; ++I) P[I] = Bits.Get(1);
			else for (int32 S = 0; S < M.Subsets; ++S) P[2 * S] = P[2 * S + 1] = Bits.Get(1);
			for (int32 I = 0; I < Endpoints; ++I)
			{
				for (int32 C = 0; C < 3; ++C) E[I][C] = (E[I][C] << 1) | P[I];
				if (AlphaBits) E[I][3] = (E[I][3] << 1) | P[I];
			}
			++ColorBits;
			if (AlphaBits) ++AlphaBits;
		}
		for (int32 I = 0; I < Endpoints; ++I)
		{
			for (int32 C = 0; C < 3; ++C) E[I][C] = ExpandBits(E[I][C], ColorBits);
			if (AlphaBits) E[I][3] = ExpandBits(E[I][3], AlphaBits);
		}
		auto SubsetOf = [&](int32 I) -> int32
		{
			return M.Subsets == 2 ? (Partitions2[Partition] >> I) & 1 : (M.Subsets == 3 ? Partitions3[Partition][I] : 0);
		};
		auto IsAnchor = [&](int32 I)
		{
			return I == 0 || (M.Subsets == 2 && I == Anchor2[Partition]) || (M.Subsets == 3 && (I == Anchor3A[Partition] || I == Anchor3B[Partition]));
		};
		int32 Index[16], Index2[16];
		for (int32 I = 0; I < 16; ++I) Index[I] = Bits.Get(M.IndexBits - (IsAnchor(I) ? 1 : 0));
		if (M.Index2Bits) for (int32 I = 0; I < 16; ++I) Index2[I] = Bits.Get(M.Index2Bits - (I == 0 ? 1 : 0));
		for (int32 I = 0; I < 16; ++I)
		{
			const int32* E0 = E[2 * SubsetOf(I)];
			const int32* E1 = E0 + 4;
			int32 CI = Index[I], CB = M.IndexBits, AI = Index[I], AB = M.IndexBits;
			if (M.Index2Bits)
			{
				if (IndexSel) { CI = Index2[I]; CB = M.Index2Bits; }
				else { AI = Index2[I]; AB = M.Index2Bits; }
			}
			for (int32 C = 0; C < 3; ++C) Out[I][C] = Interpolate(E0[C], E1[C], CI, CB);
			Out[I][3] = Interpolate(E0[3], E1[3], AI, AB);
			if (Rotation) Swap(Out[I][3], Out[I][Rotation - 1]);
		}
	}

	void DecodeBc1(const uint8* B, uint8 Out[16][4], bool bAlwaysFourColours, bool& bPunchThrough)
	{
		const uint16 C0 = uint16(B[0] | (B[1] << 8)), C1 = uint16(B[2] | (B[3] << 8));
		int32 P[4][4];
		auto Expand = [](uint16 C, int32* O)
		{
			const int32 R = (C >> 11) & 31, G = (C >> 5) & 63, Bl = C & 31;
			O[0] = (R << 3) | (R >> 2); O[1] = (G << 2) | (G >> 4); O[2] = (Bl << 3) | (Bl >> 2); O[3] = 255;
		};
		Expand(C0, P[0]);
		Expand(C1, P[1]);
		const bool bFour = bAlwaysFourColours || C0 > C1;
		for (int32 C = 0; C < 3; ++C)
		{
			if (bFour) { P[2][C] = (2 * P[0][C] + P[1][C] + 1) / 3; P[3][C] = (P[0][C] + 2 * P[1][C] + 1) / 3; }
			else { P[2][C] = (P[0][C] + P[1][C] + 1) / 2; P[3][C] = 0; }
		}
		P[2][3] = 255;
		P[3][3] = bFour ? 255 : 0;
		const uint32 Indices = B[4] | (B[5] << 8) | (B[6] << 16) | (uint32(B[7]) << 24);
		for (int32 I = 0; I < 16; ++I)
		{
			const int32 S = (Indices >> (2 * I)) & 3;
			for (int32 C = 0; C < 4; ++C) Out[I][C] = uint8(P[S][C]);
			bPunchThrough |= !bFour && S == 3;
		}
	}

	void DecodeBc4(const uint8* B, uint8 Out[16][4], int32 Channel)
	{
		int32 P[8] = { B[0], B[1] };
		if (P[0] > P[1]) for (int32 I = 1; I <= 6; ++I) P[I + 1] = ((7 - I) * P[0] + I * P[1] + 3) / 7;
		else
		{
			for (int32 I = 1; I <= 4; ++I) P[I + 1] = ((5 - I) * P[0] + I * P[1] + 2) / 5;
			P[6] = 0;
			P[7] = 255;
		}
		uint64 Indices = 0;
		for (int32 I = 0; I < 6; ++I) Indices |= uint64(B[2 + I]) << (8 * I);
		for (int32 I = 0; I < 16; ++I) Out[I][Channel] = uint8(P[(Indices >> (3 * I)) & 7]);
	}

	/** sRGB <-> linear for filtering colour maps in light, not in display terms. */
	struct FGammaTables
	{
		float ToLinear[256];
		uint8 ToSrgb[16384];
		FGammaTables()
		{
			for (int32 I = 0; I < 256; ++I)
			{
				const float S = I / 255.f;
				ToLinear[I] = S <= 0.04045f ? S / 12.92f : FMath::Pow((S + 0.055f) / 1.055f, 2.4f);
			}
			for (int32 I = 0; I < 16384; ++I)
			{
				const float L = I / 16383.f;
				const float S = L <= 0.0031308f ? L * 12.92f : 1.055f * FMath::Pow(L, 1.f / 2.4f) - 0.055f;
				ToSrgb[I] = uint8(FMath::Clamp(FMath::RoundToInt(S * 255.f), 0, 255));
			}
		}
	};
	const FGammaTables& Gamma() { static const FGammaTables Tables; return Tables; }

	/** One output row (W/2 wide) from two RGBA rows of width W. */
	void HalveRows(const uint8* A, const uint8* B, int32 W, uint8* Out, bool bSRGB)
	{
		const FGammaTables& G = Gamma();
		for (int32 X = 0; X < W / 2; ++X)
		{
			const uint8* A0 = A + X * 8; const uint8* B0 = B + X * 8;
			uint8* O = Out + X * 4;
			for (int32 C = 0; C < 4; ++C)
			{
				if (bSRGB && C < 3)
				{
					const float L = (G.ToLinear[A0[C]] + G.ToLinear[A0[C + 4]] + G.ToLinear[B0[C]] + G.ToLinear[B0[C + 4]]) * 0.25f;
					O[C] = G.ToSrgb[FMath::Clamp(int32(L * 16383.f + 0.5f), 0, 16383)];
				}
				else
				{
					O[C] = uint8((A0[C] + A0[C + 4] + B0[C] + B0[C + 4] + 2) >> 2);
				}
			}
		}
	}

	bool NeedsEncoder(EDdsFormat Format) { return Format != EDdsFormat::RGBA8 && Format != EDdsFormat::BGRA8; }
	bool Supported(EDdsFormat Format)
	{
		switch (Format)
		{
		case EDdsFormat::BC1: case EDdsFormat::BC3: case EDdsFormat::BC4: case EDdsFormat::BC5: case EDdsFormat::BC7:
		case EDdsFormat::RGBA8: case EDdsFormat::BGRA8:
			return true;
		default:
			return false; // BC2 (rare) and BC6H (HDR, which the game doesn't use for flat maps)
		}
	}
}

bool CEMipGen::IsAvailable()
{
#if CE_WITH_ISPC_TEXCOMP
	static const bool bLoaded = []
	{
		const FString Path = FPaths::EngineDir() / TEXT("Binaries/ThirdParty/Intel/ISPCTexComp/Win64-Release/ispc_texcomp.dll");
		void* Handle = FPlatformProcess::GetDllHandle(*Path);
		if (!Handle) UE_LOG(LogCEWorld, Warning, TEXT("Mip generation: block compressor %s didn't load; textures without mips keep their one size"), *Path);
		return Handle != nullptr;
	}();
	return bLoaded;
#else
	return false;
#endif
}

bool CEMipGen::DecodeBlocks(EDdsFormat Format, const uint8* Src, int32 Width, int32 Height, uint8* OutRgba, bool* bOutPunchThrough)
{
	if (!Supported(Format) || Width % 4 != 0 || Height % 4 != 0) return false;
	if (!NeedsEncoder(Format))
	{
		FMemory::Memcpy(OutRgba, Src, int64(Width) * Height * 4);
		return true;
	}
	const int32 BlockBytes = FDdsImage::BlockBytes(Format);
	bool bPunch = false;
	uint8 Px[16][4];
	for (int32 BY = 0; BY < Height / 4; ++BY)
	{
		for (int32 BX = 0; BX < Width / 4; ++BX)
		{
			const uint8* B = Src + (int64(BY) * (Width / 4) + BX) * BlockBytes;
			switch (Format)
			{
			case EDdsFormat::BC1: DecodeBc1(B, Px, false, bPunch); break;
			case EDdsFormat::BC3: DecodeBc1(B + 8, Px, true, bPunch); DecodeBc4(B, Px, 3); break;
			case EDdsFormat::BC4:
				DecodeBc4(B, Px, 0);
				for (int32 I = 0; I < 16; ++I) { Px[I][1] = Px[I][2] = 0; Px[I][3] = 255; }
				break;
			case EDdsFormat::BC5:
				DecodeBc4(B, Px, 0);
				DecodeBc4(B + 8, Px, 1);
				for (int32 I = 0; I < 16; ++I) { Px[I][2] = 0; Px[I][3] = 255; }
				break;
			default: DecodeBc7(B, Px); break;
			}
			for (int32 Y = 0; Y < 4; ++Y)
			{
				FMemory::Memcpy(OutRgba + ((int64(BY) * 4 + Y) * Width + BX * 4) * 4, Px[Y * 4], 16);
			}
		}
	}
	if (bOutPunchThrough) *bOutPunchThrough = bPunch;
	return true;
}

bool CEMipGen::EncodeBlocks(EDdsFormat Format, const uint8* Rgba, int32 Width, int32 Height, uint8* Out)
{
	if (!Supported(Format) || Width % 4 != 0 || Height % 4 != 0) return false;
	if (!NeedsEncoder(Format))
	{
		FMemory::Memcpy(Out, Rgba, int64(Width) * Height * 4);
		return true;
	}
#if CE_WITH_ISPC_TEXCOMP
	if (!IsAvailable()) return false;
	// In bands of block rows across worker threads (each block is encoded on its own).
	constexpr int32 BandRows = 64;
	const int32 Bands = FMath::DivideAndRoundUp(Height, BandRows);
	const int64 BandOutBytes = FDdsImage::MipSize(Format, Width, BandRows);
	ParallelFor(Bands, [&](int32 Band)
	{
		const int32 Y0 = Band * BandRows;
		const int32 Rows = FMath::Min(BandRows, Height - Y0);
		const uint8* In = Rgba + int64(Y0) * Width * 4;
		uint8* Dest = Out + BandOutBytes * Band;
		TArray<uint8> Channels;
		rgba_surface Surface{ const_cast<uint8*>(In), Width, Rows, Width * 4 };
		if (Format == EDdsFormat::BC4 || Format == EDdsFormat::BC5)
		{
			const int32 N = Format == EDdsFormat::BC4 ? 1 : 2;
			Channels.SetNumUninitialized(Width * Rows * N);
			for (int32 P = 0; P < Width * Rows; ++P) for (int32 C = 0; C < N; ++C) Channels[P * N + C] = In[P * 4 + C];
			Surface = rgba_surface{ Channels.GetData(), Width, Rows, Width * N };
		}
		switch (Format)
		{
		case EDdsFormat::BC1: CompressBlocksBC1(&Surface, Dest); break;
		case EDdsFormat::BC3: CompressBlocksBC3(&Surface, Dest); break;
		case EDdsFormat::BC4: CompressBlocksBC4(&Surface, Dest); break;
		case EDdsFormat::BC5: CompressBlocksBC5(&Surface, Dest); break;
		default:
		{
			bool bAlpha = false;
			for (int64 P = 0; P < int64(Width) * Rows && !bAlpha; ++P) bAlpha = In[P * 4 + 3] != 255;
			bc7_enc_settings Settings;
			if (bAlpha) GetProfile_alpha_veryfast(&Settings);
			else GetProfile_veryfast(&Settings);
			CompressBlocksBC7(&Surface, Dest, &Settings);
			break;
		}
		}
	});
	return true;
#else
	return false;
#endif
}

bool CEMipGen::GenerateMips(FDdsImage& Image, bool bSRGB, FString* OutSkipReason)
{
	auto Skip = [OutSkipReason](const TCHAR* Why) { if (OutSkipReason) *OutSkipReason = Why; return false; };
	if (Image.Mips.Num() != 1 || Image.Faces != 1) return Skip(TEXT("has mips or is a cube map"));
	const EDdsFormat Format = Image.Format;
	const int32 W = Image.Mips[0].Width, H = Image.Mips[0].Height;
	if (!FMath::IsPowerOfTwo(W) || !FMath::IsPowerOfTwo(H) || FMath::Min(W, H) < 8) return Skip(TEXT("not a power of two of at least 8"));
	if (!Supported(Format)) return Skip(TEXT("format not handled"));
	if (NeedsEncoder(Format) && !IsAvailable()) return Skip(TEXT("no block compressor"));
	if (Image.Mips[0].Offset < 0 || Image.Mips[0].Offset + FDdsImage::MipSize(Format, W, H) > Image.Data.Num()) return Skip(TEXT("data short"));

	const double Start = FPlatformTime::Seconds();
	// Level 1 straight from level 0, a band of 4 rows (one block row) at a time: the full size is never held decoded.
	int32 LW = W / 2, LH = H / 2;
	TArray64<uint8> Level;
	Level.SetNumUninitialized(int64(LW) * LH * 4);
	const uint8* Top = Image.Data.GetData() + Image.Mips[0].Offset;
	const int64 BandBytes = FDdsImage::MipSize(Format, W, 4);
	std::atomic<bool> bPunchThrough = false;
	ParallelFor(H / 4, [&](int32 Band)
	{
		TArray<uint8> Rows;
		Rows.SetNumUninitialized(W * 16);
		bool bPunch = false;
		DecodeBlocks(Format, Top + BandBytes * Band, W, 4, Rows.GetData(), &bPunch);
		if (bPunch) bPunchThrough = true;
		uint8* Out = Level.GetData() + int64(Band) * 2 * LW * 4;
		HalveRows(Rows.GetData(), Rows.GetData() + W * 4, W, Out, bSRGB);
		HalveRows(Rows.GetData() + W * 8, Rows.GetData() + W * 12, W, Out + LW * 4, bSRGB);
	});
	if (bPunchThrough)
	{
		return Skip(TEXT("BC1 cut-out alpha (the encoder keeps colour only)"));
	}
	const double DecodeEnd = FPlatformTime::Seconds();

	TArray64<uint8> Encoded;
	TArray<FDdsImage::FMip> Added;
	while (FMath::Min(LW, LH) >= 4)
	{
		const int64 Size = FDdsImage::MipSize(Format, LW, LH);
		const int64 At = Encoded.Num();
		Encoded.AddUninitialized(Size);
		if (!EncodeBlocks(Format, Level.GetData(), LW, LH, Encoded.GetData() + At)) return Skip(TEXT("encode failed"));
		Added.Add({ LW, LH, Image.Data.Num() + At, Size });
		if (FMath::Min(LW, LH) == 4) break;
		TArray64<uint8> Next;
		Next.SetNumUninitialized(int64(LW / 2) * (LH / 2) * 4);
		const int32 NW = LW / 2;
		ParallelFor(LH / 2, [&](int32 Y)
		{
			HalveRows(Level.GetData() + int64(2 * Y) * LW * 4, Level.GetData() + int64(2 * Y + 1) * LW * 4, LW, Next.GetData() + int64(Y) * NW * 4, bSRGB);
		});
		Level = MoveTemp(Next);
		LW /= 2;
		LH /= 2;
	}
	Image.Data.Append(Encoded);
	Image.Mips.Append(Added);
	if (OutSkipReason) *OutSkipReason = FString::Printf(TEXT("format %d, decode %.0f ms, encode %.0f ms"), int32(Format),
		(DecodeEnd - Start) * 1000.0, (FPlatformTime::Seconds() - DecodeEnd) * 1000.0);
	return true;
}
