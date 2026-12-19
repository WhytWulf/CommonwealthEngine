// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CEAudioEffects.h"
#include "CEWorld/CEAudioDecode.h"
#include "Misc/AutomationTest.h"

namespace AudioEffectTests
{
	FCEPcm Sine(float Hz, float Seconds, float Level = 0.5f, int32 Rate = 44100)
	{
		FCEPcm P;
		P.Channels = 1;
		P.SampleRate = Rate;
		const int32 N = int32(Seconds * Rate);
		P.Samples.SetNum(N);
		for (int32 i = 0; i < N; ++i) P.Samples[i] = int16(FMath::RoundToInt(Level * 32767.f * FMath::Sin(2.f * PI * Hz * i / Rate)));
		return P;
	}
	/** RMS of a range (fraction 0-1 of the samples), linear. */
	double Rms(const FCEPcm& P, double From = 0.25, double To = 1.0)
	{
		const int32 A = int32(P.Samples.Num() * From), B = int32(P.Samples.Num() * To);
		double Sum = 0.0;
		for (int32 i = A; i < B; ++i) Sum += FMath::Square(P.Samples[i] / 32768.0);
		return B > A ? FMath::Sqrt(Sum / (B - A)) : 0.0;
	}
	int32 Peak(const FCEPcm& P)
	{
		int32 M = 0;
		for (const int16 S : P.Samples) M = FMath::Max(M, FMath::Abs(int32(S)));
		return M;
	}
	FAudioEffectChain One(const FAudioEffect& E)
	{
		FAudioEffectChain C;
		C.Effects.Add(E);
		return C;
	}
}
using namespace AudioEffectTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEAudioEffectTest, "CommonwealthEngine.World.AudioEffects",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEAudioEffectTest::RunTest(const FString&)
{
	FAudioEffect Filter;
	Filter.Type = FAudioEffect::EType::Filter;
	Filter.Q = 0.7071f;
	{
		// A low-pass at 500 Hz keeps 100 Hz and takes most of 5 kHz away; a high-pass the other way round.
		Filter.FilterMode = FAudioEffect::EFilter::LowPass;
		Filter.Frequency = 500.f;
		FCEPcm Low = Sine(100.f, 0.5f), High = Sine(5000.f, 0.5f);
		const double LowBefore = Rms(Low), HighBefore = Rms(High);
		CEAudio::ApplyEffectChain(Low, One(Filter), false);
		CEAudio::ApplyEffectChain(High, One(Filter), false);
		TestTrue(TEXT("low-pass keeps lows"), Rms(Low) > LowBefore * 0.9);
		TestTrue(TEXT("low-pass cuts highs (> 30 dB)"), Rms(High) < HighBefore * 0.03);
		Filter.FilterMode = FAudioEffect::EFilter::HighPass;
		FCEPcm Low2 = Sine(50.f, 0.5f), High2 = Sine(5000.f, 0.5f);
		CEAudio::ApplyEffectChain(Low2, One(Filter), false);
		CEAudio::ApplyEffectChain(High2, One(Filter), false);
		TestTrue(TEXT("high-pass cuts lows"), Rms(Low2) < LowBefore * 0.05);
		TestTrue(TEXT("high-pass keeps highs"), Rms(High2) > HighBefore * 0.9);
	}
	{
		// Overdrive: quiet stays as it was, loud peaks are held under the upper threshold.
		FAudioEffect Drive;
		Drive.Type = FAudioEffect::EType::Overdrive;
		Drive.InputGain = 1.f; Drive.OutputGain = 1.f; Drive.LowerThreshold = 0.25f; Drive.UpperThreshold = 0.5f;
		FCEPcm Quiet = Sine(440.f, 0.2f, 0.2f), Loud = Sine(440.f, 0.2f, 1.f);
		const int32 QuietPeak = Peak(Quiet);
		CEAudio::ApplyEffectChain(Quiet, One(Drive), false);
		CEAudio::ApplyEffectChain(Loud, One(Drive), false);
		TestTrue(TEXT("quiet unchanged"), FMath::Abs(Peak(Quiet) - QuietPeak) < 50);
		TestTrue(TEXT("loud held under the upper threshold"), Peak(Loud) <= int32(0.5f * 32767.f) + 2 && Peak(Loud) > int32(0.4f * 32767.f));
	}
	{
		// Delay: a click comes back after the delay, softer each time, and a sound that ends gains the echoes' tail.
		FAudioEffect Delay;
		Delay.Type = FAudioEffect::EType::Delay;
		Delay.DelayMs = 100; Delay.Feedback = 0.5f; Delay.WetMix = 0.5f;
		FCEPcm Click;
		Click.Channels = 1; Click.SampleRate = 1000;
		Click.Samples.SetNumZeroed(50);
		Click.Samples[0] = 20000;
		CEAudio::ApplyEffectChain(Click, One(Delay), false);
		TestTrue(TEXT("grew a tail"), Click.Samples.Num() > 50);
		if (Click.Samples.Num() > 200)
		{
			TestEqual(TEXT("dry half at once"), int32(Click.Samples[0]), 10000);
			TestEqual(TEXT("first echo after 100 ms"), int32(Click.Samples[100]), 10000);
			TestEqual(TEXT("second, half of that"), int32(Click.Samples[200]), 5000);
		}
		FCEPcm Loop = Sine(440.f, 0.5f);
		const int32 N = Loop.Samples.Num();
		CEAudio::ApplyEffectChain(Loop, One(Delay), true);
		TestEqual(TEXT("a loop keeps its length"), Loop.Samples.Num(), N);
	}
	{
		// Disabled or unknown effects do nothing.
		FAudioEffect Off = Filter;
		Off.bEnabled = false;
		FCEPcm P = Sine(5000.f, 0.1f);
		const TArray<int16> Before = P.Samples;
		TestFalse(TEXT("nothing ran"), CEAudio::ApplyEffectChain(P, One(Off), false));
		TestTrue(TEXT("untouched"), P.Samples == Before);
	}
	return true;
}

#endif
