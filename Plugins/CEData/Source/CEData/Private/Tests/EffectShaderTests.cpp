// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/EffectShader.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "Misc/AutomationTest.h"

namespace EffectShaderTests
{
	void Field(FRecordData& R, const char (&Tag)[5], TConstArrayView<uint8> Bytes)
	{
		const uint32 T = CEData::MakeTag(Tag);
		R.Data.Append(reinterpret_cast<const uint8*>(&T), 4);
		const uint16 Size = uint16(Bytes.Num());
		R.Data.Append(reinterpret_cast<const uint8*>(&Size), 2);
		R.Data.Append(Bytes.GetData(), Bytes.Num());
	}
	void Text(FRecordData& R, const char (&Tag)[5], const char* S)
	{
		Field(R, Tag, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(S), int32(FCStringAnsi::Strlen(S)) + 1));
	}
	template <typename T> void Put(TArray<uint8>& B, int32 Offset, T V) { FMemory::Memcpy(B.GetData() + Offset, &V, sizeof(T)); }
}
using namespace EffectShaderTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEEffectShaderTest, "CommonwealthEngine.Data.Records.EffectShader",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEEffectShaderTest::RunTest(const FString&)
{
	// CryoCorpseFXS's values: added (source alpha, one), an ice tile through a palette, a pale blue edge.
	FRecordData R;
	R.Type = CEData::MakeTag("EFSH");
	R.Plugin = FName(TEXT("Test.esm"));
	TArray<uint8> D;
	D.SetNumZeroed(157);
	Put<uint32>(D, 0, 5);
	Put<uint32>(D, 4, 1);
	Put<uint32>(D, 8, 7);
	Put<float>(D, 24, 10.f);
	Put<float>(D, 28, 0.15f);
	Put<float>(D, 48, 1.f);
	const uint8 Edge[4] = { 0xAD, 0xD8, 0xF8, 0x00 };
	FMemory::Memcpy(D.GetData() + 52, Edge, 4);
	Put<float>(D, 60, 2.25f);
	Put<float>(D, 64, 10.f);
	Put<float>(D, 68, 0.125f);
	Put<float>(D, 80, 0.05f);
	Put<float>(D, 84, 0.125f);
	Put<uint32>(D, 88, 2);
	Put<uint32>(D, 145, 0x2u);
	Put<float>(D, 149, 2.f);
	Put<float>(D, 153, 3.f);
	Text(R, "EDID", "CryoCorpseFXS");
	Text(R, "ICON", "Effects\\IceTile_d.dds");
	const uint8 Empty[1] = { 0 };
	Field(R, "NAM7", Empty);
	Text(R, "NAM8", "Effects\\Gradients\\CritCryoGrad.dds");
	Field(R, "DATA", {});
	Field(R, "DNAM", D);
	FString Error;
	R.ParseFields(Error);

	FEffectShader S;
	TestTrue(TEXT("decodes"), CEData::DecodeEffectShader(R, S));
	TestEqual(TEXT("fill"), S.FillTexture, FString(TEXT("textures/effects/icetile_d.dds")));
	TestEqual(TEXT("palette"), S.PaletteTexture, FString(TEXT("textures/effects/gradients/critcryograd.dds")));
	TestTrue(TEXT("no holes"), S.HolesTexture.IsEmpty());
	TestTrue(TEXT("additive"), S.IsAdditive());
	TestEqual(TEXT("edge colour"), S.EdgeColor, FColor(0xAD, 0xD8, 0xF8, 0));
	TestEqual(TEXT("edge full"), S.Edge.Full, 0.125f);
	TestEqual(TEXT("fill persistent"), S.Fill.Persistent, 0.15f);
	TestEqual(TEXT("palette colour"), S.Flags & FEffectShader::MembraneGrayscaleColor, uint32(FEffectShader::MembraneGrayscaleColor));
	TestEqual(TEXT("uv scale"), S.FillUVScale, FVector2f(2.f, 3.f));
	// Fill: no fade in, so full at once; out over ten seconds to the persistent level.
	TestEqual(TEXT("fill at start"), S.Fill.At(0.f), 0.05f);
	TestTrue(TEXT("fill fading"), FMath::IsNearlyEqual(S.Fill.At(5.f), 0.1f, 1e-4f));
	TestEqual(TEXT("fill kept"), S.Fill.At(100.f), 0.15f);
	TestEqual(TEXT("edge held"), S.Edge.At(1.f), 0.125f);

	// Colour keys: between two by their times; keys that don't advance in time are ignored.
	FEffectShader Keys;
	Keys.FillColors[0] = FColor::Black;
	Keys.FillColors[1] = FColor::White;
	Keys.FillColorTimes[1] = 2.f;
	TestTrue(TEXT("halfway"), FMath::IsNearlyEqual(Keys.FillColorAt(1.f).R, 0.5f, 1e-3f));
	TestEqual(TEXT("last key"), Keys.FillColorAt(9.f).R, 1.f);

	// A record cut short (an older form) isn't read.
	FRecordData Old;
	Old.Type = R.Type;
	Field(Old, "DNAM", TConstArrayView<uint8>(D.GetData(), 100));
	Old.ParseFields(Error);
	TestFalse(TEXT("old layout"), CEData::DecodeEffectShader(Old, S));
	return true;
}

#endif
