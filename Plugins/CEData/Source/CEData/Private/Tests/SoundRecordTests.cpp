// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/SoundRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "Misc/AutomationTest.h"

namespace SoundRecordTests
{
	struct FSoundBuilder
	{
		FRecordData R;
		explicit FSoundBuilder(const char (&Type)[5]) { R.Type = CEData::MakeTag(Type); R.Plugin = FName(TEXT("Test.esm")); }
		FSoundBuilder& Field(const char (&Tag)[5], TConstArrayView<uint8> Bytes)
		{
			const uint32 T = CEData::MakeTag(Tag);
			R.Data.Append(reinterpret_cast<const uint8*>(&T), 4);
			const uint16 Size = uint16(Bytes.Num());
			R.Data.Append(reinterpret_cast<const uint8*>(&Size), 2);
			R.Data.Append(Bytes.GetData(), Bytes.Num());
			return *this;
		}
		template <typename T> FSoundBuilder& Value(const char (&Tag)[5], const T& V) { return Field(Tag, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(&V), sizeof(T))); }
		FSoundBuilder& Text(const char (&Tag)[5], const char* S) { return Field(Tag, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(S), int32(FCStringAnsi::Strlen(S)) + 1)); }
		const FRecordData& Done() { FString Error; R.ParseFields(Error); return R; }
	};

	void Put(TArray<uint8>& B, const char* Tag) { B.Append(reinterpret_cast<const uint8*>(Tag), 4); }
	template <typename T> void Put(TArray<uint8>& B, T V) { B.Append(reinterpret_cast<const uint8*>(&V), sizeof(T)); }
}
using namespace SoundRecordTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESoundRecordTest, "CommonwealthEngine.Data.Records.Sound",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCESoundRecordTest::RunTest(const FString&)
{
	{
		// A looping standard descriptor with two files, category, output model and the BNAM values.
		FSoundBuilder B("SNDR");
		const uint8 Loop[4] = { 0, 0x08, 0, 0 };
		const uint8 Values[6] = { uint8(int8(-5)), 10, 128, 3, 0xF4, 0x01 };
		B.Text("EDID", "TestSound").Value("CNAM", uint32(0x1EEF540A)).Value("GNAM", uint32(0x123)).Text("ANAM", "FX\\Door\\Open01.wav")
			.Text("ANAM", "FX\\Door\\Open02.wav").Value("ONAM", uint32(0x456)).Field("LNAM", Loop).Field("BNAM", Values);
		FSoundDescriptor S;
		TestTrue(TEXT("decodes"), CEData::DecodeSoundDescriptor(B.Done(), S));
		TestEqual(TEXT("two files"), S.Files.Num(), 2);
		TestEqual(TEXT("file"), S.Files[1], FString(TEXT("FX\\Door\\Open02.wav")));
		TestTrue(TEXT("loops"), S.Looping == FSoundDescriptor::ELooping::Loop);
		TestEqual(TEXT("shift"), int32(S.FrequencyShiftPercent), -5);
		TestEqual(TEXT("variance"), int32(S.FrequencyVariancePercent), 10);
		TestEqual(TEXT("attenuation 5 dB"), S.StaticAttenuationDb, 5.f);
		TestEqual(TEXT("category"), S.Category.LocalId, uint32(0x123));
		TestEqual(TEXT("output model"), S.OutputModel.LocalId, uint32(0x456));
		TestEqual(TEXT("path"), CEData::SoundFilePath(S.Files[0]), FString(TEXT("sound/fx/door/open01.wav")));
	}
	{
		// A reverb (the game's IntVault111Reverb bytes) and an effect chain (the in-world TV's: high-pass, overdrive, low-pass) plus a delay.
		const uint8 Data[14] = { 0xa5, 0x03, 0xf8, 0x2a, 0xfa, 0xfe, 0x00, 0x02, 0x64, 0x1d, 0x78, 0x32, 0x64, 0x00 };
		FSoundBuilder B("REVB");
		B.Text("EDID", "IntVault111Reverb").Field("DATA", Data).Value("ANAM", uint32(2));
		FReverbParameters V;
		TestTrue(TEXT("reverb decodes"), CEData::DecodeReverb(B.Done(), V));
		TestEqual(TEXT("decay"), V.DecayMs, 933.f);
		TestEqual(TEXT("hf reference"), V.HfReferenceHz, 11000.f);
		TestEqual(TEXT("room"), V.RoomDb, -6.f);
		TestEqual(TEXT("room hf"), V.RoomHfDb, -2.f);
		TestEqual(TEXT("reverb level"), V.ReverbDb, 2.f);
		TestEqual(TEXT("reverb delay"), V.ReverbDelayMs, 120.f);
		TestEqual(TEXT("diffusion"), V.Diffusion, 0.5f);
		TestEqual(TEXT("class"), V.Class, uint32(2));

		TArray<uint8> Hp, Od, Lp, Dl;
		Put(Hp, uint32(1)); Put(Hp, 500.f); Put(Hp, 3.f); Put(Hp, uint32(0));
		Put(Od, uint32(1)); Put(Od, 0.135f); Put(Od, 0.966f); Put(Od, 0.501f); Put(Od, 0.123f);
		Put(Lp, uint32(1)); Put(Lp, 4000.f); Put(Lp, 3.7f); Put(Lp, uint32(1));
		Put(Dl, uint32(0)); Put(Dl, 0.6f); Put(Dl, 0.15f); Put(Dl, uint32(100));
		FSoundBuilder C("AECH");
		C.Text("EDID", "AudioEffectChainInWorldRadioTV").Value("KNAM", uint32(0xEF575F7F)).Field("DNAM", Hp).Value("KNAM", uint32(0x864804BE)).Field("DNAM", Od)
			.Value("KNAM", uint32(0xEF575F7F)).Field("DNAM", Lp).Value("KNAM", uint32(0x18837B4F)).Field("DNAM", Dl);
		FAudioEffectChain Chain;
		TestTrue(TEXT("chain decodes"), CEData::DecodeAudioEffectChain(C.Done(), Chain));
		if (TestEqual(TEXT("four effects"), Chain.Effects.Num(), 4))
		{
			TestTrue(TEXT("high-pass"), Chain.Effects[0].Type == FAudioEffect::EType::Filter && Chain.Effects[0].FilterMode == FAudioEffect::EFilter::HighPass);
			TestEqual(TEXT("its frequency"), Chain.Effects[0].Frequency, 500.f);
			TestTrue(TEXT("overdrive"), Chain.Effects[1].Type == FAudioEffect::EType::Overdrive);
			TestEqual(TEXT("its lower threshold"), Chain.Effects[1].LowerThreshold, 0.123f);
			TestTrue(TEXT("low-pass"), Chain.Effects[2].FilterMode == FAudioEffect::EFilter::LowPass);
			TestTrue(TEXT("delay"), Chain.Effects[3].Type == FAudioEffect::EType::Delay && Chain.Effects[3].DelayMs == 100);
			TestFalse(TEXT("disabled"), Chain.Effects[3].bEnabled);
		}
	}
	{
		// A region: a map section (ignored), then sounds: override, priority 0x37, music, two entries.
		TArray<uint8> Map, Snd, Sa;
		Put(Map, uint32(4)); Put(Map, uint32(0x3200));
		Put(Snd, uint32(7)); Put(Snd, uint8(1)); Put(Snd, uint8(0x37)); Put(Snd, uint16(0));
		Put(Sa, uint32(0x0D9803)); Put(Sa, uint32(3)); Put(Sa, 1.f);
		Put(Sa, uint32(0x039C9B)); Put(Sa, uint32(1)); Put(Sa, 0.05f);
		FSoundBuilder G("REGN");
		G.Text("EDID", "AudioExtSanctuaryHills").Field("RDAT", Map).Text("RDMP", "Sanctuary").Field("RDAT", Snd).Value("RDMO", uint32(0x0D4C3E)).Field("RDSA", Sa);
		FRegionSounds Region;
		TestTrue(TEXT("region sounds decode"), CEData::DecodeRegionSounds(G.Done(), Region));
		TestTrue(TEXT("override"), Region.bOverride);
		TestEqual(TEXT("priority"), int32(Region.Priority), 0x37);
		TestEqual(TEXT("music"), Region.Music.LocalId, 0x0D4C3Eu);
		if (TestEqual(TEXT("two sounds"), Region.Sounds.Num(), 2))
		{
			TestEqual(TEXT("loop bed"), Region.Sounds[0].Sound.LocalId, 0x0D9803u);
			TestEqual(TEXT("its classes"), Region.Sounds[1].Flags, 1u);
			TestEqual(TEXT("its chance"), Region.Sounds[1].Chance, 0.05f);
		}
		FSoundBuilder M("REGN");
		M.Field("RDAT", Map);
		TestFalse(TEXT("a map-only region has no sounds"), CEData::DecodeRegionSounds(M.Done(), Region));
	}
	{
		// A loudspeaker (DN070's): its model, frequency 1.0, volume 0.75, on, no static. A transmitter: 1.0 within 512-513.
		const uint8 Radr[] = { 0x4a, 0x9c, 0x24, 0x00, 0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x40, 0x3f, 0x01, 0x01 };
		FSoundBuilder A("ACTI");
		A.Text("EDID", "DN070_JamaicaPlainTurretHallRadio").Field("RADR", Radr);
		FRadioReceiver Radio;
		TestTrue(TEXT("radio decodes"), CEData::DecodeRadioReceiver(A.Done(), Radio));
		TestEqual(TEXT("its model"), Radio.SoundModel.LocalId, 0x249C4Au);
		TestEqual(TEXT("frequency"), Radio.Frequency, 1.f);
		TestEqual(TEXT("volume"), Radio.Volume, 0.75f);
		TestTrue(TEXT("starts on"), Radio.bStartsActive && Radio.bNoSignalStatic);
		const uint8 Xrdo[] = { 0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x00, 0x44, 0x00, 0x40, 0x00, 0x44, 0x00, 0x00, 0x00, 0x00 };
		FSoundBuilder T("REFR");
		T.Field("XRDO", Xrdo);
		FRadioTransmitter Tx;
		TestTrue(TEXT("transmitter decodes"), CEData::DecodeRadioTransmitter(T.Done(), Tx));
		TestEqual(TEXT("its frequency"), Tx.Frequency, 1.f);
		TestEqual(TEXT("its range"), Tx.MaxRange, 513.f);
		TestFalse(TEXT("radius type"), Tx.IsEverywhere());
		FSoundBuilder N("ACTI");
		N.Text("EDID", "Lamp");
		TestFalse(TEXT("not a radio"), CEData::DecodeRadioReceiver(N.Done(), Radio));
	}
	{
		// A condition: IsRaining == 1, ORed with the next.
		FSoundBuilder B("SNDR");
		uint8 Ctda[32] = {};
		Ctda[0] = 0x01;
		const float One = 1.f;
		FMemory::Memcpy(Ctda + 4, &One, 4);
		Ctda[8] = 62;
		B.Value("CNAM", uint32(0x1EEF540A)).Text("ANAM", "a.wav").Field("CTDA", Ctda);
		FSoundDescriptor S;
		CEData::DecodeSoundDescriptor(B.Done(), S);
		TestEqual(TEXT("one condition"), S.Conditions.Num(), 1);
		if (S.Conditions.Num() == 1)
		{
			TestEqual(TEXT("IsRaining"), int32(S.Conditions[0].Function), 62);
			TestTrue(TEXT("ORed"), S.Conditions[0].bOr);
			TestEqual(TEXT("value"), S.Conditions[0].Value, 1.f);
		}
	}
	{
		// Compound: children, no files.
		FSoundBuilder B("SNDR");
		B.Value("CNAM", uint32(0x54651A43)).Value("DNAM", uint32(0x10)).Value("DNAM", uint32(0x11));
		FSoundDescriptor S;
		CEData::DecodeSoundDescriptor(B.Done(), S);
		TestTrue(TEXT("compound"), S.Type == FSoundDescriptor::EType::Compound);
		TestEqual(TEXT("children"), S.Children.Num(), 2);
	}
	{
		FSoundBuilder B("SOPM");
		const uint8 Nam1[4] = { 0x01, 0, 0, 20 };
		const float Attn[4] = { 0.f, 0.f, 100.f, 2500.f };
		const uint8 Curves[8] = { 0, 50, 80, 95, 50, 20, 5, 0 };
		TArray<uint8> AttnBytes(reinterpret_cast<const uint8*>(Attn), 16);
		AttnBytes.Append(Curves, 8);
		B.Field("NAM1", Nam1).Value("MNAM", uint32(0)).Value("VNAM", int16(300)).Field("ATTN", AttnBytes);
		FSoundOutputModel M;
		TestTrue(TEXT("SOPM decodes"), CEData::DecodeSoundOutputModel(B.Done(), M));
		TestTrue(TEXT("positional"), M.IsPositional());
		TestEqual(TEXT("fade start"), M.FadeOutStart, 100.f);
		TestEqual(TEXT("fade end"), M.FadeOutEnd, 2500.f);
		TestEqual(TEXT("static 3 dB"), M.StaticAttenuationDb, 3.f);
		TestEqual(TEXT("reverb"), int32(M.ReverbSendPercent), 20);
	}
	{
		FSoundBuilder B("MUSC");
		const uint8 Data[4] = { 60, 0, 0x2C, 0x01 };
		const uint32 Tracks[2] = { 0x20, 0x21 };
		B.Value("FNAM", uint32(FMusicType::CycleTracks)).Field("PNAM", Data).Value("WNAM", 3.f)
			.Field("TNAM", TConstArrayView<uint8>(reinterpret_cast<const uint8*>(Tracks), 8));
		FMusicType M;
		TestTrue(TEXT("MUSC decodes"), CEData::DecodeMusicType(B.Done(), M));
		TestEqual(TEXT("priority"), int32(M.Priority), 60);
		TestEqual(TEXT("ducking 3 dB"), M.DuckingDb, 3.f);
		TestEqual(TEXT("fade"), M.FadeSeconds, 3.f);
		TestEqual(TEXT("tracks"), M.Tracks.Num(), 2);
	}
	{
		FSoundBuilder B("MUST");
		const float Loop[2] = { 2.5f, 30.f };
		TArray<uint8> LoopBytes(reinterpret_cast<const uint8*>(Loop), 8);
		const uint32 Count = 0xFFFFFFFFu;
		LoopBytes.Append(reinterpret_cast<const uint8*>(&Count), 4);
		B.Value("CNAM", uint32(0x6ED7E048)).Value("FLTV", 31.f).Text("ANAM", "Data\\Music\\Special\\Vault.xwm").Field("LNAM", LoopBytes);
		FMusicTrack T;
		TestTrue(TEXT("MUST decodes"), CEData::DecodeMusicTrack(B.Done(), T));
		TestTrue(TEXT("single"), T.Type == FMusicTrack::EType::Single);
		TestEqual(TEXT("loop begins"), T.LoopBegin, 2.5f);
		TestEqual(TEXT("loops forever"), T.LoopCount, 0xFFFFFFFFu);
		TestEqual(TEXT("file"), T.File, FString(TEXT("Data\\Music\\Special\\Vault.xwm")));
	}
	{
		// A FUZ: lip data, then an xWMA RIFF with fmt, dpds and data.
		TArray<uint8> Riff;
		Put(Riff, "RIFF"); Put(Riff, uint32(0)); Put(Riff, "XWMA");
		Put(Riff, "fmt "); Put(Riff, uint32(18));
		Put(Riff, uint16(0x161)); Put(Riff, uint16(1)); Put(Riff, uint32(44100)); Put(Riff, uint32(4000)); Put(Riff, uint16(2230)); Put(Riff, uint16(16)); Put(Riff, uint16(0));
		Put(Riff, "dpds"); Put(Riff, uint32(8)); Put(Riff, uint32(8192)); Put(Riff, uint32(16384));
		Put(Riff, "data"); Put(Riff, uint32(6)); for (int32 i = 0; i < 6; ++i) Put(Riff, uint8(i));
		TArray<uint8> Fuz;
		Put(Fuz, "FUZE"); Put(Fuz, uint32(1)); Put(Fuz, uint32(3)); Put(Fuz, uint8(7)); Put(Fuz, uint8(8)); Put(Fuz, uint8(9));
		Fuz.Append(Riff);
		FAudioFile F;
		FString Error;
		TestTrue(TEXT("FUZ parses"), CEData::ParseAudioFile(TConstArrayView64<uint8>(Fuz.GetData(), Fuz.Num()), F, Error));
		TestTrue(TEXT("WMA2"), F.Codec == FAudioFile::ECodec::Wma2);
		TestEqual(TEXT("lip"), F.LipSize, int64(3));
		TestEqual(TEXT("block"), int32(F.BlockAlign), 2230);
		TestEqual(TEXT("data at"), F.DataOffset, int64(15 + 12 + 26 + 16 + 8));
		TestEqual(TEXT("data size"), F.DataSize, int64(6));
		TestEqual(TEXT("expected PCM"), F.ExpectedPcmBytes(), int64(16384));
		TArray<uint8> Bad = Fuz;
		Bad[12 + 3] = 'X';
		TestFalse(TEXT("broken RIFF refused"), CEData::ParseAudioFile(TConstArrayView64<uint8>(Bad.GetData(), Bad.Num()), F, Error));
	}
	return true;
}

#endif
