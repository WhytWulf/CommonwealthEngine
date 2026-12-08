// SPDX-License-Identifier: MIT
#include "CEData/DdsFile.h"

namespace
{
	constexpr uint32 FourCC(char A, char B, char C, char D)
	{
		return uint32(uint8(A)) | (uint32(uint8(B)) << 8) | (uint32(uint8(C)) << 16) | (uint32(uint8(D)) << 24);
	}

	uint32 ReadU32(const TArray64<uint8>& B, int64 At)
	{
		uint32 V = 0;
		FMemory::Memcpy(&V, B.GetData() + At, 4);
		return V;
	}

	EDdsFormat FromDxgi(uint32 Dxgi, bool& bOutSRGB)
	{
		bOutSRGB = false;
		switch (Dxgi)
		{
		case 72: bOutSRGB = true; [[fallthrough]];
		case 70: case 71: return EDdsFormat::BC1;
		case 75: bOutSRGB = true; [[fallthrough]];
		case 73: case 74: return EDdsFormat::BC2;
		case 78: bOutSRGB = true; [[fallthrough]];
		case 76: case 77: return EDdsFormat::BC3;
		case 79: case 80: case 81: return EDdsFormat::BC4;
		case 82: case 83: case 84: return EDdsFormat::BC5;
		case 94: case 95: case 96: return EDdsFormat::BC6H;
		case 99: bOutSRGB = true; [[fallthrough]];
		case 97: case 98: return EDdsFormat::BC7;
		case 29: bOutSRGB = true; [[fallthrough]];
		case 27: case 28: return EDdsFormat::RGBA8;
		case 91: bOutSRGB = true; [[fallthrough]];
		case 87: case 90: return EDdsFormat::BGRA8;
		default: return EDdsFormat::Unknown;
		}
	}
}

int32 FDdsImage::BlockBytes(EDdsFormat Format)
{
	switch (Format)
	{
	case EDdsFormat::BC1: case EDdsFormat::BC4: return 8;
	case EDdsFormat::BC2: case EDdsFormat::BC3: case EDdsFormat::BC5: case EDdsFormat::BC6H: case EDdsFormat::BC7: return 16;
	case EDdsFormat::RGBA8: case EDdsFormat::BGRA8: return 4;
	default: return 0;
	}
}

int64 FDdsImage::MipSize(EDdsFormat Format, int32 Width, int32 Height)
{
	if (IsBlockCompressed(Format))
	{
		return int64(FMath::Max(1, (Width + 3) / 4)) * FMath::Max(1, (Height + 3) / 4) * BlockBytes(Format);
	}
	return int64(Width) * Height * BlockBytes(Format);
}

bool CEData::ReadDds(TArray64<uint8>&& Bytes, FDdsImage& Out, FString& OutError)
{
	Out = FDdsImage();
	if (Bytes.Num() < 128 || ReadU32(Bytes, 0) != FourCC('D', 'D', 'S', ' '))
	{
		OutError = TEXT("not a DDS file");
		return false;
	}
	const uint32 Height = ReadU32(Bytes, 12);
	const uint32 Width = ReadU32(Bytes, 16);
	const uint32 Depth = ReadU32(Bytes, 24);
	const uint32 MipCount = FMath::Max(1u, ReadU32(Bytes, 28));
	const uint32 PfFlags = ReadU32(Bytes, 80);
	const uint32 PfFourCC = ReadU32(Bytes, 84);
	const uint32 BitCount = ReadU32(Bytes, 88);
	const uint32 RMask = ReadU32(Bytes, 92);
	const uint32 Caps2 = ReadU32(Bytes, 112);

	if (Width == 0 || Height == 0 || Width > 16384 || Height > 16384)
	{
		OutError = FString::Printf(TEXT("bad DDS size %ux%u"), Width, Height);
		return false;
	}
	if ((Caps2 & 0x200000) != 0 && Depth > 1)
	{
		OutError = TEXT("volume DDS not supported");
		return false;
	}
	if ((Caps2 & 0x200) != 0)
	{
		// A cube map: all six faces, or it can't be drawn as one.
		if ((Caps2 & 0xFC00) != 0xFC00)
		{
			OutError = TEXT("cube map without all six faces");
			return false;
		}
		Out.Faces = 6;
	}

	int64 DataOffset = 128;
	bool bSwizzle24 = false;
	if ((PfFlags & 0x4) != 0) // DDPF_FOURCC
	{
		switch (PfFourCC)
		{
		case FourCC('D', 'X', 'T', '1'): Out.Format = EDdsFormat::BC1; break;
		case FourCC('D', 'X', 'T', '2'): case FourCC('D', 'X', 'T', '3'): Out.Format = EDdsFormat::BC2; break;
		case FourCC('D', 'X', 'T', '4'): case FourCC('D', 'X', 'T', '5'): Out.Format = EDdsFormat::BC3; break;
		case FourCC('A', 'T', 'I', '1'): case FourCC('B', 'C', '4', 'U'): case FourCC('B', 'C', '4', 'S'): Out.Format = EDdsFormat::BC4; break;
		case FourCC('A', 'T', 'I', '2'): case FourCC('B', 'C', '5', 'U'): case FourCC('B', 'C', '5', 'S'): Out.Format = EDdsFormat::BC5; break;
		case FourCC('D', 'X', '1', '0'):
		{
			if (Bytes.Num() < 148)
			{
				OutError = TEXT("truncated DX10 header");
				return false;
			}
			Out.Format = FromDxgi(ReadU32(Bytes, 128), Out.bSRGB);
			if (ReadU32(Bytes, 140) > 1)
			{
				OutError = TEXT("texture array DDS not supported");
				return false;
			}
			if ((ReadU32(Bytes, 136) & 0x4) != 0)
			{
				Out.Faces = 6;
			}
			DataOffset = 148;
			if (Out.Format == EDdsFormat::Unknown)
			{
				OutError = FString::Printf(TEXT("unsupported DXGI format %u"), ReadU32(Bytes, 128));
				return false;
			}
			break;
		}
		default:
			OutError = FString::Printf(TEXT("unsupported FourCC %08X"), PfFourCC);
			return false;
		}
	}
	else if ((PfFlags & 0x40) != 0 && BitCount == 32) // DDPF_RGB
	{
		Out.Format = RMask == 0x00FF0000 ? EDdsFormat::BGRA8 : EDdsFormat::RGBA8;
	}
	else if ((PfFlags & 0x40) != 0 && BitCount == 24 && RMask == 0x00FF0000)
	{
		Out.Format = EDdsFormat::BGRA8;
		bSwizzle24 = true;
	}
	else
	{
		OutError = FString::Printf(TEXT("unsupported DDS pixel format (flags %08X, %u bpp)"), PfFlags, BitCount);
		return false;
	}

	Out.Width = int32(Width);
	Out.Height = int32(Height);
	if (Out.Faces > 1)
	{
		if (bSwizzle24)
		{
			OutError = TEXT("24-bit cube map not supported");
			return false;
		}
		// Faces one after another, each with its whole declared mip chain.
		int32 FW = Out.Width, FH = Out.Height;
		for (uint32 i = 0; i < MipCount; ++i)
		{
			Out.FaceStride += FDdsImage::MipSize(Out.Format, FW, FH);
			FW = FMath::Max(1, FW / 2);
			FH = FMath::Max(1, FH / 2);
		}
	}
	// The last face's copy of a mip must be there too.
	const int64 LastFace = Out.FaceStride * (Out.Faces - 1);
	int64 At = DataOffset;
	int32 W = Out.Width, H = Out.Height;
	for (uint32 i = 0; i < MipCount; ++i)
	{
		const int64 Size = bSwizzle24 ? int64(W) * H * 3 : FDdsImage::MipSize(Out.Format, W, H);
		if (At + LastFace + Size > Bytes.Num())
		{
			break; // keep the complete mips
		}
		Out.Mips.Add({ W, H, At - DataOffset, Size });
		At += Size;
		W = FMath::Max(1, W / 2);
		H = FMath::Max(1, H / 2);
	}
	if (Out.Mips.Num() == 0)
	{
		OutError = TEXT("DDS has no complete mip data");
		return false;
	}

	if (bSwizzle24)
	{
		// Expand BGR to BGRA.
		TArray64<uint8> Expanded;
		TArray<FDdsImage::FMip> Mips;
		for (const FDdsImage::FMip& Mip : Out.Mips)
		{
			FDdsImage::FMip M = Mip;
			M.Offset = Expanded.Num();
			M.Size = int64(Mip.Width) * Mip.Height * 4;
			const uint8* Src = Bytes.GetData() + DataOffset + Mip.Offset;
			for (int64 p = 0; p < int64(Mip.Width) * Mip.Height; ++p)
			{
				Expanded.Append({ Src[p * 3], Src[p * 3 + 1], Src[p * 3 + 2], uint8(255) });
			}
			Mips.Add(M);
		}
		Out.Mips = MoveTemp(Mips);
		Out.Data = MoveTemp(Expanded);
		return true;
	}

	Bytes.RemoveAt(0, DataOffset, EAllowShrinking::No);
	Out.Data = MoveTemp(Bytes);
	return true;
}
