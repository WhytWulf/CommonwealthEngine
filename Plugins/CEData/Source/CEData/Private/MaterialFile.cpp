// SPDX-License-Identifier: MIT
#include "CEData/MaterialFile.h"
#include "CEData/NifFile.h"

namespace
{
	class FMatReader
	{
	public:
		explicit FMatReader(TConstArrayView64<uint8> InBytes) : Bytes(InBytes) {}
		bool Ok() const { return !bError; }

		template <typename T> T Get()
		{
			T V{};
			if (Pos + int64(sizeof(T)) > Bytes.Num()) { bError = true; return V; }
			FMemory::Memcpy(&V, Bytes.GetData() + Pos, sizeof(T));
			Pos += sizeof(T);
			return V;
		}
		bool Bool() { return Get<uint8>() != 0; }
		int64 Remaining() const { return Bytes.Num() - Pos; }
		FString String()
		{
			const uint32 N = Get<uint32>();
			if (N > 1024 || Pos + N > Bytes.Num()) { bError = true; return FString(); }
			int64 Len = 0;
			while (Len < N && Bytes[Pos + Len] != 0) ++Len;
			FString S = FString::ConstructFromPtrSize(reinterpret_cast<const ANSICHAR*>(Bytes.GetData() + Pos), int32(Len));
			Pos += N;
			return S;
		}

	private:
		TConstArrayView64<uint8> Bytes;
		int64 Pos = 0;
		bool bError = false;
	};
}

bool CEData::ReadMaterialFile(TConstArrayView64<uint8> Bytes, FMaterialFile& Out, FString& OutError)
{
	Out = FMaterialFile();
	FMatReader R(Bytes);
	const uint32 Magic = R.Get<uint32>();
	if (Magic != 0x4D534742) // "BGSM"
	{
		OutError = Magic == 0x4D454742 ? TEXT("effect material (.bgem), not a lighting material") : TEXT("not a BGSM file");
		return false;
	}
	const uint32 V = Out.Version = R.Get<uint32>();
	const uint32 TileFlags = R.Get<uint32>();
	Out.bTileU = (TileFlags & 0x2) != 0;
	Out.bTileV = (TileFlags & 0x1) != 0;
	Out.UVOffset.X = R.Get<float>(); Out.UVOffset.Y = R.Get<float>();
	Out.UVScale.X = R.Get<float>(); Out.UVScale.Y = R.Get<float>();
	Out.Alpha = R.Get<float>();
	Out.AlphaBlendMode = R.Get<uint8>();
	R.Get<uint32>(); // source blend
	R.Get<uint32>(); // destination blend
	Out.AlphaTestRef = R.Get<uint8>();
	Out.bAlphaTest = R.Bool();
	R.Bool(); // z write
	R.Bool(); // z test
	R.Bool(); // screen-space reflections
	R.Bool(); // wetness SSR
	Out.bDecal = R.Bool();
	Out.bTwoSided = R.Bool();
	R.Bool(); // decal no fade
	R.Bool(); // non-occluder
	Out.bRefraction = R.Bool();
	R.Bool(); // refraction falloff
	Out.RefractionPower = R.Get<float>();
	if (V < 10)
	{
		R.Bool();       // environment mapping
		R.Get<float>(); // environment mask scale
	}
	else
	{
		R.Bool(); // depth bias
	}
	R.Bool(); // grayscale to palette colour
	if (V >= 6)
	{
		R.Get<uint8>(); // mask writes
	}

	Out.Diffuse = TextureDataPath(R.String());
	Out.Normal = TextureDataPath(R.String());
	Out.SmoothSpec = TextureDataPath(R.String());
	R.String(); // greyscale
	if (V > 2)
	{
		Out.Glow = TextureDataPath(R.String());
	}
	else
	{
		R.String(); // environment
		Out.Glow = TextureDataPath(R.String());
	}
	if (!R.Ok())
	{
		OutError = FString::Printf(TEXT("truncated BGSM (version %u)"), V);
		return false;
	}
	return true;
}

bool CEData::ReadEffectMaterialFile(TConstArrayView64<uint8> Bytes, FEffectMaterialFile& Out, FString& OutError)
{
	Out = FEffectMaterialFile();
	FMatReader R(Bytes);
	if (R.Get<uint32>() != 0x4D454742) // "BGEM"
	{
		OutError = TEXT("not a BGEM file");
		return false;
	}
	// Header shared with BGSM.
	const uint32 V = Out.Version = R.Get<uint32>();
	const uint32 TileFlags = R.Get<uint32>();
	Out.bTileU = (TileFlags & 0x2) != 0;
	Out.bTileV = (TileFlags & 0x1) != 0;
	Out.UVOffset.X = R.Get<float>(); Out.UVOffset.Y = R.Get<float>();
	Out.UVScale.X = R.Get<float>(); Out.UVScale.Y = R.Get<float>();
	Out.Alpha = R.Get<float>();
	Out.AlphaBlendMode = R.Get<uint8>();
	Out.SourceBlend = R.Get<uint32>();
	Out.DestinationBlend = R.Get<uint32>();
	Out.AlphaTestRef = R.Get<uint8>();
	Out.bAlphaTest = R.Bool();
	Out.bZWrite = R.Bool();
	R.Bool(); // z test
	R.Bool(); // screen-space reflections
	R.Bool(); // wetness SSR
	Out.bDecal = R.Bool();
	Out.bTwoSided = R.Bool();
	R.Bool(); // decal no fade
	R.Bool(); // non-occluder
	Out.bRefraction = R.Bool();
	R.Bool(); // refraction falloff
	Out.RefractionPower = R.Get<float>();
	if (V < 10)
	{
		R.Bool();       // environment mapping
		R.Get<float>(); // environment mask scale
	}
	else
	{
		R.Bool(); // depth bias
	}
	R.Bool(); // grayscale to palette colour
	if (V >= 6)
	{
		R.Get<uint8>(); // mask writes
	}

	// Effect part.
	Out.BaseTexture = TextureDataPath(R.String());
	Out.GrayscaleTexture = TextureDataPath(R.String());
	R.String(); // environment map
	Out.NormalTexture = TextureDataPath(R.String());
	R.String(); // environment mask
	if (V >= 11)
	{
		R.String(); // specular
		R.String(); // lighting
		R.String(); // glow
	}
	if (V >= 10)
	{
		R.Bool();       // environment mapping
		R.Get<float>(); // environment mask scale
	}
	R.Bool(); // blood
	Out.bEffectLighting = R.Bool();
	Out.bFalloff = R.Bool();
	Out.bFalloffColor = R.Bool();
	Out.bGrayscaleToPaletteAlpha = R.Bool();
	Out.bSoft = R.Bool();
	Out.BaseColor.R = R.Get<float>(); Out.BaseColor.G = R.Get<float>(); Out.BaseColor.B = R.Get<float>();
	Out.BaseColorScale = R.Get<float>();
	Out.FalloffStartAngle = R.Get<float>();
	Out.FalloffStopAngle = R.Get<float>();
	Out.FalloffStartOpacity = R.Get<float>();
	Out.FalloffStopOpacity = R.Get<float>();
	Out.LightingInfluence = R.Get<float>();
	R.Get<uint8>(); // environment map min LOD
	Out.SoftDepth = R.Get<float>();
	if (!R.Ok())
	{
		OutError = FString::Printf(TEXT("truncated BGEM (version %u)"), V);
		return false;
	}
	// Later versions (other games) append more; what's read so far is still valid.
	Out.UnreadBytes = R.Remaining();
	return true;
}
