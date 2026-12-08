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
		Out.bEnvironmentMapping = R.Bool();
		Out.EnvMapMaskScale = R.Get<float>();
	}
	else
	{
		R.Bool(); // depth bias
	}
	Out.bGrayscaleToPaletteColor = R.Bool();
	if (V >= 6)
	{
		R.Get<uint8>(); // mask writes
	}

	Out.Diffuse = TextureDataPath(R.String());
	Out.Normal = TextureDataPath(R.String());
	Out.SmoothSpec = TextureDataPath(R.String());
	Out.GrayscaleTexture = TextureDataPath(R.String());
	if (V > 2)
	{
		Out.Glow = TextureDataPath(R.String());
	}
	else
	{
		Out.EnvMap = TextureDataPath(R.String());
		Out.Glow = TextureDataPath(R.String());
		R.String(); // inner layer
		Out.Wrinkles = TextureDataPath(R.String());
		R.String(); // displacement
		// The rest is read for Fallout 4 versions only (later games reorder it).
		auto Color3 = [&R]() { FLinearColor C(0, 0, 0, 1); C.R = R.Get<float>(); C.G = R.Get<float>(); C.B = R.Get<float>(); return C; };
		R.Bool();       // editor alpha ref
		R.Bool();       // rim lighting
		R.Get<float>(); // rim power
		Out.BackLightPower = R.Get<float>();
		Out.bSubsurface = R.Bool();
		Out.SubsurfaceRolloff = R.Get<float>();
		R.Bool();       // specular enabled
		Out.SpecularColor = Color3();
		Out.SpecularMult = R.Get<float>();
		Out.Smoothness = R.Get<float>();
		R.Get<float>(); // fresnel power
		for (int32 i = 0; i < 6; ++i) R.Get<float>(); // wetness: spec scale, spec power, min var, env map scale, fresnel, metalness
		R.String();     // root material
		R.Bool();       // anisotropic lighting
		Out.bEmitEnabled = R.Bool();
		if (Out.bEmitEnabled)
		{
			Out.EmittanceColor = Color3();
		}
		Out.EmittanceMult = R.Get<float>();
		R.Bool();       // model-space normals
		Out.bExternalEmittance = R.Bool();
		R.Bool();       // back lighting
		R.Bool(); R.Bool(); R.Bool(); R.Bool(); R.Bool(); // receive shadows, hide secret, cast shadows, dissolve fade, assume shadowmask
		Out.bGlowMap = R.Bool();
		R.Bool();       // environment mapping window
		Out.bEye = R.Bool();
		Out.bHair = R.Bool();
		Color3();       // hair tint
		R.Bool();       // tree
		Out.bFaceGen = R.Bool();
		Out.bSkinTint = R.Bool();
		R.Bool();       // tessellate
		for (int32 i = 0; i < 5; ++i) R.Get<float>(); // displacement bias and scale, tessellation PN scale, base factor, fade distance
		R.Get<float>(); // grayscale-to-palette scale
		if (V >= 1)
		{
			R.Bool();   // skew specular alpha
		}
		Out.UnreadBytes = R.Remaining();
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
		Out.bEnvironmentMapping = R.Bool();
		Out.EnvMapScale = R.Get<float>();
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
	Out.EnvMapTexture = TextureDataPath(R.String());
	Out.NormalTexture = TextureDataPath(R.String());
	Out.EnvMapMaskTexture = TextureDataPath(R.String());
	if (V >= 11)
	{
		R.String(); // specular
		R.String(); // lighting
		R.String(); // glow
	}
	if (V >= 10)
	{
		Out.bEnvironmentMapping = R.Bool();
		Out.EnvMapScale = R.Get<float>();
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
