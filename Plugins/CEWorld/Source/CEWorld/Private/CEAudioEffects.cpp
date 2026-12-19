// SPDX-License-Identifier: MIT
#include "CEWorld/CEAudioEffects.h"
#include "CEWorld/CEAudioDecode.h"

namespace
{
	/** A two-pole filter (the RBJ audio EQ cookbook's), one per channel. */
	struct FFilter
	{
		double B0 = 1, B1 = 0, B2 = 0, A1 = 0, A2 = 0;
		void Design(FAudioEffect::EFilter Mode, double Frequency, double Q, double Rate)
		{
			const double F = FMath::Clamp(Frequency, 10.0, Rate * 0.49);
			const double W = 2.0 * PI * F / Rate, C = FMath::Cos(W), Alpha = FMath::Sin(W) / (2.0 * FMath::Max(Q, 0.05));
			double b0, b1, b2;
			switch (Mode)
			{
			case FAudioEffect::EFilter::HighPass: b0 = (1.0 + C) / 2.0; b1 = -(1.0 + C); b2 = b0; break;
			case FAudioEffect::EFilter::BandPass: b0 = Alpha; b1 = 0.0; b2 = -Alpha; break;
			case FAudioEffect::EFilter::Notch: b0 = 1.0; b1 = -2.0 * C; b2 = 1.0; break;
			default: b0 = (1.0 - C) / 2.0; b1 = 1.0 - C; b2 = b0; break;
			}
			const double A0 = 1.0 + Alpha;
			B0 = b0 / A0; B1 = b1 / A0; B2 = b2 / A0; A1 = -2.0 * C / A0; A2 = (1.0 - Alpha) / A0;
		}
	};

	/**
	 * Overdrive: the signal driven by its input gain into a soft clipper, linear up to the lower threshold and bending
	 * towards the upper one above it; then the output gain. The drive is made up after the clipper (over the input gain),
	 * so quiet passages keep their level and the loud ones break up. (The records' gains sit near their lower thresholds:
	 * the game's radios and helmets distort their peaks.)
	 */
	float Overdrive(float X, const FAudioEffect& E)
	{
		const float In = FMath::Max(E.InputGain, 1e-3f);
		const float Lower = FMath::Clamp(E.LowerThreshold, 1e-3f, 1.f), Upper = FMath::Max(E.UpperThreshold, Lower + 1e-3f);
		const float D = X * In, A = FMath::Abs(D);
		float Y = A;
		if (A > Lower) Y = Lower + (Upper - Lower) * FMath::Tanh((A - Lower) / (Upper - Lower));
		return FMath::Sign(D) * Y / In * E.OutputGain;
	}
}

bool CEAudio::ApplyEffectChain(FCEPcm& Pcm, const FAudioEffectChain& Chain, bool bLoops)
{
	const int32 Ch = FMath::Max(1, Pcm.Channels);
	int64 Frames = Pcm.Frames();
	if (Frames == 0 || Pcm.SampleRate <= 0) return false;
	bool bAny = false;
	for (const FAudioEffect& E : Chain.Effects) bAny |= E.bEnabled && E.Type != FAudioEffect::EType::Unknown;
	if (!bAny) return false;

	// A delay's tail: until its echoes fall below -60 dB (3 s at most), for sounds that end.
	int64 Tail = 0;
	if (!bLoops)
	{
		for (const FAudioEffect& E : Chain.Effects)
		{
			if (!E.bEnabled || E.Type != FAudioEffect::EType::Delay || E.DelayMs == 0 || E.WetMix <= 0.f) continue;
			const double Fb = FMath::Clamp<double>(E.Feedback, 0.0, 0.95);
			const double Repeats = Fb > 0.01 ? FMath::Loge(0.001) / FMath::Loge(Fb) + 1.0 : 1.0;
			Tail += FMath::Min<int64>(int64(Repeats * E.DelayMs * Pcm.SampleRate / 1000.0), int64(Pcm.SampleRate) * 3);
		}
		Tail = FMath::Min<int64>(Tail, int64(Pcm.SampleRate) * 3);
	}
	const int64 Total = Frames + Tail;
	TArray<float> Buf;
	Buf.SetNumZeroed(Total * Ch);
	for (int64 i = 0; i < Frames * Ch; ++i) Buf[i] = Pcm.Samples[i] / 32768.f;

	for (const FAudioEffect& E : Chain.Effects)
	{
		if (!E.bEnabled) continue;
		switch (E.Type)
		{
		case FAudioEffect::EType::Filter:
		{
			FFilter F;
			F.Design(E.FilterMode, E.Frequency, E.Q, Pcm.SampleRate);
			for (int32 c = 0; c < Ch; ++c)
			{
				double X1 = 0, X2 = 0, Y1 = 0, Y2 = 0;
				for (int64 f = 0; f < Total; ++f)
				{
					float& S = Buf[f * Ch + c];
					const double Y = F.B0 * S + F.B1 * X1 + F.B2 * X2 - F.A1 * Y1 - F.A2 * Y2;
					X2 = X1; X1 = S; Y2 = Y1; Y1 = Y;
					S = float(Y);
				}
			}
			break;
		}
		case FAudioEffect::EType::Overdrive:
			for (float& S : Buf) S = Overdrive(S, E);
			break;
		case FAudioEffect::EType::Delay:
		{
			const int64 Delay = int64(double(E.DelayMs) * Pcm.SampleRate / 1000.0);
			if (Delay <= 0) break;
			const float Fb = FMath::Clamp(E.Feedback, 0.f, 0.95f), Wet = FMath::Clamp(E.WetMix, 0.f, 1.f);
			for (int32 c = 0; c < Ch; ++c)
			{
				TArray<float> Line;
				Line.SetNumZeroed(Delay);
				int64 At = 0;
				for (int64 f = 0; f < Total; ++f)
				{
					float& S = Buf[f * Ch + c];
					const float Echo = Line[At];
					// A looping sound's echoes carry round into its start (its last delay's worth is played again there).
					Line[At] = S + Echo * Fb;
					At = (At + 1) % Delay;
					S = S * (1.f - Wet) + Echo * Wet;
				}
				if (bLoops)
				{
					for (int64 f = 0; f < FMath::Min(Delay, Total); ++f) Buf[f * Ch + c] += Line[(At + f) % Delay] * Wet;
				}
			}
			break;
		}
		default: break;
		}
	}

	Pcm.Samples.SetNumUninitialized(Total * Ch);
	for (int64 i = 0; i < Total * Ch; ++i) Pcm.Samples[i] = int16(FMath::Clamp(FMath::RoundToInt(Buf[i] * 32767.f), -32768, 32767));
	return true;
}
