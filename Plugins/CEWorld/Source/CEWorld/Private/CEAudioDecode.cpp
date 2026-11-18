// SPDX-License-Identifier: MIT
#include "CEWorld/CEAudioDecode.h"
#include "CEData/SoundRecords.h"
#include "CEWorld/CEWorldLog.h"

#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include <objbase.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <wmcodecdsp.h>
#include "Windows/HideWindowsPlatformTypes.h"
#endif

void FCEPcm::ToMono()
{
	if (Channels <= 1) return;
	const int64 N = Frames();
	TArray<int16> Mono;
	Mono.SetNumUninitialized(N);
	for (int64 f = 0; f < N; ++f)
	{
		int32 Sum = 0;
		for (int32 c = 0; c < Channels; ++c) Sum += Samples[f * Channels + c];
		Mono[f] = int16(Sum / Channels);
	}
	Samples = MoveTemp(Mono);
	Channels = 1;
}

namespace
{
	bool DecodePcm(TConstArrayView64<uint8> Bytes, const FAudioFile& F, FCEPcm& Out, FString& OutError)
	{
		const uint8* Data = Bytes.GetData() + F.DataOffset;
		const int32 Bits = F.Codec == FAudioFile::ECodec::Float ? 32 : F.BitsPerSample;
		const int32 Step = Bits / 8;
		if (Step < 1 || Step > 4)
		{
			OutError = FString::Printf(TEXT("%d-bit PCM"), Bits);
			return false;
		}
		const int64 N = F.DataSize / Step;
		Out.Samples.SetNumUninitialized(N);
		for (int64 i = 0; i < N; ++i)
		{
			const uint8* P = Data + i * Step;
			int32 V = 0;
			if (F.Codec == FAudioFile::ECodec::Float) { float X; FMemory::Memcpy(&X, P, 4); V = FMath::Clamp(int32(X * 32767.f), -32768, 32767); }
			else if (Step == 1) V = (int32(P[0]) - 128) << 8;
			else if (Step == 2) V = int16(P[0] | P[1] << 8);
			else if (Step == 3) V = int16(P[1] | P[2] << 8);
			else V = int16(P[2] | P[3] << 8);
			Out.Samples[i] = int16(V);
		}
		return true;
	}

	// IMA ADPCM (public algorithm: step table and index table from the IMA recommendation).
	const int16 ImaSteps[89] = { 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
		107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282,
		1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
		11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767 };
	const int8 ImaIndex[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

	bool DecodeIma(TConstArrayView64<uint8> Bytes, const FAudioFile& F, FCEPcm& Out, FString& OutError)
	{
		const int32 Ch = F.Channels, Block = F.BlockAlign;
		if (Ch < 1 || Ch > 2 || Block < 4 * Ch)
		{
			OutError = TEXT("IMA ADPCM layout");
			return false;
		}
		const uint8* Data = Bytes.GetData() + F.DataOffset;
		for (int64 B = 0; B + Block <= F.DataSize; B += Block)
		{
			const uint8* P = Data + B;
			int32 Pred[2], Index[2];
			for (int32 c = 0; c < Ch; ++c)
			{
				Pred[c] = int16(P[c * 4] | P[c * 4 + 1] << 8);
				Index[c] = FMath::Clamp<int32>(P[c * 4 + 2], 0, 88);
				Out.Samples.Add(int16(Pred[c]));
			}
			const int32 Body = Block - 4 * Ch;
			const uint8* Q = P + 4 * Ch;
			// Data comes in 4-byte (8-sample) runs per channel.
			TArray<int16> Run[2];
			for (int32 o = 0; o + 4 * Ch <= Body; o += 4 * Ch)
			{
				for (int32 c = 0; c < Ch; ++c)
				{
					for (int32 k = 0; k < 8; ++k)
					{
						const uint8 Byte = Q[o + c * 4 + k / 2];
						const int32 Nibble = (k & 1) ? Byte >> 4 : Byte & 15;
						const int32 Step = ImaSteps[Index[c]];
						int32 Diff = Step >> 3;
						if (Nibble & 1) Diff += Step >> 2;
						if (Nibble & 2) Diff += Step >> 1;
						if (Nibble & 4) Diff += Step;
						Pred[c] = FMath::Clamp(Nibble & 8 ? Pred[c] - Diff : Pred[c] + Diff, -32768, 32767);
						Index[c] = FMath::Clamp(Index[c] + ImaIndex[Nibble], 0, 88);
						Run[c].Add(int16(Pred[c]));
					}
				}
				for (int32 k = 0; k < 8; ++k)
				{
					for (int32 c = 0; c < Ch; ++c) Out.Samples.Add(Run[c][k]);
				}
				Run[0].Reset();
				Run[1].Reset();
			}
		}
		return true;
	}

	// Microsoft ADPCM (public: coefficient pairs from the format block, 7-byte headers per channel).
	bool DecodeMsAdpcm(TConstArrayView64<uint8> Bytes, const FAudioFile& F, FCEPcm& Out, FString& OutError)
	{
		static const int32 Adapt[16] = { 230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230 };
		int32 Coef1[16] = { 256, 512, 0, 192, 240, 460, 392 }, Coef2[16] = { 0, -256, 0, 64, 0, -208, -232 };
		int32 NumCoef = 7;
		if (F.FormatExtra.Num() >= 4)
		{
			const uint8* E = F.FormatExtra.GetData();
			NumCoef = FMath::Min<int32>(E[2] | E[3] << 8, 16);
			for (int32 i = 0; i < NumCoef && 4 + i * 4 + 4 <= F.FormatExtra.Num(); ++i)
			{
				Coef1[i] = int16(E[4 + i * 4] | E[5 + i * 4] << 8);
				Coef2[i] = int16(E[6 + i * 4] | E[7 + i * 4] << 8);
			}
		}
		const int32 Ch = F.Channels, Block = F.BlockAlign;
		if (Ch < 1 || Ch > 2 || Block < 7 * Ch)
		{
			OutError = TEXT("MS ADPCM layout");
			return false;
		}
		const uint8* Data = Bytes.GetData() + F.DataOffset;
		for (int64 B = 0; B + Block <= F.DataSize; B += Block)
		{
			const uint8* P = Data + B;
			int32 Pred[2], Delta[2], S1[2], S2[2];
			for (int32 c = 0; c < Ch; ++c) Pred[c] = FMath::Min<int32>(P[c], NumCoef - 1);
			const uint8* H = P + Ch;
			auto S16 = [](const uint8* X) { return int32(int16(X[0] | X[1] << 8)); };
			for (int32 c = 0; c < Ch; ++c) Delta[c] = S16(H + c * 2);
			for (int32 c = 0; c < Ch; ++c) S1[c] = S16(H + Ch * 2 + c * 2);
			for (int32 c = 0; c < Ch; ++c) S2[c] = S16(H + Ch * 4 + c * 2);
			for (int32 c = 0; c < Ch; ++c) Out.Samples.Add(int16(S2[c]));
			for (int32 c = 0; c < Ch; ++c) Out.Samples.Add(int16(S1[c]));
			int32 c = 0;
			for (const uint8* Q = P + 7 * Ch; Q < P + Block; ++Q)
			{
				for (int32 Half = 0; Half < 2; ++Half)
				{
					const int32 Nibble = Half ? *Q & 15 : *Q >> 4;
					const int32 Signed = Nibble & 8 ? Nibble - 16 : Nibble;
					int32 Next = (S1[c] * Coef1[Pred[c]] + S2[c] * Coef2[Pred[c]]) / 256 + Signed * Delta[c];
					Next = FMath::Clamp(Next, -32768, 32767);
					Out.Samples.Add(int16(Next));
					S2[c] = S1[c];
					S1[c] = Next;
					Delta[c] = FMath::Max(16, Adapt[Nibble] * Delta[c] / 256);
					c = (c + 1) % Ch;
				}
			}
		}
		return true;
	}

#if PLATFORM_WINDOWS
	struct FComScope
	{
		bool bOwned = false;
		FComScope() { const HRESULT Hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED); bOwned = Hr == S_OK || Hr == S_FALSE; }
		~FComScope() { if (bOwned) CoUninitialize(); }
	};

	template <typename T>
	struct TCom
	{
		T* P = nullptr;
		~TCom() { if (P) P->Release(); }
		T* operator->() const { return P; }
		T** operator&() { return &P; }
	};

	bool MediaFoundationReady()
	{
		static const bool bReady = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
		return bReady;
	}

	/** xWMA stores no codec data; the WMA decoder wants WMAUDIO2WAVEFORMAT's three fields (samples per block,
	 *  encoder options, super block align). Options vary by encoder; the one that decodes cleanly is remembered. */
	std::atomic<int32> KnownWmaOptions{ -1 };

	bool DecodeWmaWith(TConstArrayView64<uint8> Bytes, const FAudioFile& F, const TArray<uint8>& UserData, FCEPcm& Out, FString& OutError)
	{
		TCom<IMFTransform> Decoder;
		HRESULT Hr = CoCreateInstance(CLSID_CWMADecMediaObject, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&Decoder));
		if (FAILED(Hr))
		{
			OutError = FString::Printf(TEXT("no WMA decoder (0x%08x)"), uint32(Hr));
			return false;
		}
		TCom<IMFMediaType> In;
		MFCreateMediaType(&In);
		In->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
		In->SetGUID(MF_MT_SUBTYPE, F.Codec == FAudioFile::ECodec::WmaPro ? MFAudioFormat_WMAudioV9 : MFAudioFormat_WMAudioV8);
		In->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, F.Channels);
		In->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, F.SampleRate);
		In->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, F.AvgBytesPerSecond);
		In->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, F.BlockAlign);
		In->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, F.BitsPerSample ? F.BitsPerSample : 16);
		In->SetBlob(MF_MT_USER_DATA, UserData.GetData(), UserData.Num());
		Hr = Decoder->SetInputType(0, In.P, 0);
		if (FAILED(Hr))
		{
			OutError = FString::Printf(TEXT("WMA decoder refused the format (0x%08x)"), uint32(Hr));
			return false;
		}
		// 16-bit PCM out.
		bool bOutput = false;
		for (DWORD i = 0; !bOutput; ++i)
		{
			TCom<IMFMediaType> Type;
			if (FAILED(Decoder->GetOutputAvailableType(0, i, &Type))) break;
			GUID Sub;
			UINT32 Bits = 0;
			Type->GetGUID(MF_MT_SUBTYPE, &Sub);
			Type->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &Bits);
			if (Sub == MFAudioFormat_PCM && Bits == 16) bOutput = SUCCEEDED(Decoder->SetOutputType(0, Type.P, 0));
		}
		if (!bOutput)
		{
			OutError = TEXT("WMA decoder has no 16-bit output");
			return false;
		}
		Decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
		MFT_OUTPUT_STREAM_INFO Info = {};
		Decoder->GetOutputStreamInfo(0, &Info);
		const bool bProvides = (Info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
		const DWORD OutSize = FMath::Max<DWORD>(Info.cbSize, 256 * 1024);
		TArray<uint8> Pcm;
		Pcm.Reserve(F.ExpectedPcmBytes() > 0 ? F.ExpectedPcmBytes() : F.DataSize * 8);

		auto Drain = [&]() -> bool
		{
			for (;;)
			{
				MFT_OUTPUT_DATA_BUFFER Buffer = {};
				TCom<IMFSample> Sample;
				TCom<IMFMediaBuffer> Media;
				if (!bProvides)
				{
					MFCreateSample(&Sample);
					MFCreateMemoryBuffer(OutSize, &Media);
					Sample->AddBuffer(Media.P);
					Buffer.pSample = Sample.P;
				}
				DWORD Status = 0;
				const HRESULT R = Decoder->ProcessOutput(0, 1, &Buffer, &Status);
				if (Buffer.pEvents) Buffer.pEvents->Release();
				if (R == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
				if (R == MF_E_TRANSFORM_STREAM_CHANGE)
				{
					TCom<IMFMediaType> Type;
					if (SUCCEEDED(Decoder->GetOutputAvailableType(0, 0, &Type))) Decoder->SetOutputType(0, Type.P, 0);
					continue;
				}
				if (FAILED(R))
				{
					OutError = FString::Printf(TEXT("WMA decode failed (0x%08x)"), uint32(R));
					return false;
				}
				IMFSample* Got = Buffer.pSample;
				TCom<IMFMediaBuffer> Contiguous;
				if (Got && SUCCEEDED(Got->ConvertToContiguousBuffer(&Contiguous)))
				{
					BYTE* P = nullptr;
					DWORD Len = 0;
					if (SUCCEEDED(Contiguous->Lock(&P, nullptr, &Len)))
					{
						Pcm.Append(P, Len);
						Contiguous->Unlock();
					}
				}
				if (bProvides && Got) Got->Release();
			}
		};

		const uint8* Data = Bytes.GetData() + F.DataOffset;
		const int64 Packet = F.BlockAlign ? F.BlockAlign : F.DataSize;
		for (int64 O = 0; O < F.DataSize; O += Packet)
		{
			const DWORD Len = DWORD(FMath::Min<int64>(Packet, F.DataSize - O));
			TCom<IMFSample> Sample;
			TCom<IMFMediaBuffer> Media;
			MFCreateSample(&Sample);
			MFCreateMemoryBuffer(Len, &Media);
			BYTE* P = nullptr;
			Media->Lock(&P, nullptr, nullptr);
			FMemory::Memcpy(P, Data + O, Len);
			Media->Unlock();
			Media->SetCurrentLength(Len);
			Sample->AddBuffer(Media.P);
			HRESULT R = Decoder->ProcessInput(0, Sample.P, 0);
			if (R == MF_E_NOTACCEPTING)
			{
				if (!Drain()) return false;
				R = Decoder->ProcessInput(0, Sample.P, 0);
			}
			if (FAILED(R))
			{
				OutError = FString::Printf(TEXT("WMA decoder refused packet at %lld (0x%08x)"), O, uint32(R));
				return false;
			}
			if (!Drain()) return false;
		}
		Decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
		Decoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
		if (!Drain()) return false;
		// The stream says how much it holds; extra decoder tail is cut, never padded.
		const int64 Expected = F.ExpectedPcmBytes();
		if (Expected > 0 && Pcm.Num() > Expected) Pcm.SetNum(int32(Expected));
		Out.Samples.SetNumUninitialized(Pcm.Num() / 2);
		FMemory::Memcpy(Out.Samples.GetData(), Pcm.GetData(), Out.Samples.Num() * 2);
		return true;
	}

	bool DecodeWma(TConstArrayView64<uint8> Bytes, const FAudioFile& F, FCEPcm& Out, FString& OutError)
	{
		FComScope Com;
		if (!MediaFoundationReady())
		{
			OutError = TEXT("Media Foundation isn't available");
			return false;
		}
		if (F.FormatExtra.Num() >= (F.Codec == FAudioFile::ECodec::WmaPro ? 18 : 10))
		{
			return DecodeWmaWith(Bytes, F, F.FormatExtra, Out, OutError);
		}
		if (F.Codec == FAudioFile::ECodec::WmaPro)
		{
			OutError = TEXT("WMA Pro without codec data");
			return false;
		}
		const uint32 SamplesPerBlock = F.SampleRate <= 16000 ? 512 : F.SampleRate <= 22050 ? 1024 : 2048;
		auto Make = [&](uint16 Options)
		{
			TArray<uint8> User;
			User.SetNumZeroed(10);
			FMemory::Memcpy(User.GetData(), &SamplesPerBlock, 4);
			FMemory::Memcpy(User.GetData() + 4, &Options, 2);
			const uint32 Super = F.BlockAlign;
			FMemory::Memcpy(User.GetData() + 6, &Super, 4);
			return User;
		};
		const int64 Expected = F.ExpectedPcmBytes();
		auto Good = [&](const FCEPcm& P) { return P.Samples.Num() > 0 && (Expected <= 0 || P.Samples.Num() * 2 >= Expected * 9 / 10); };
		const int32 Known = KnownWmaOptions.load();
		if (Known >= 0)
		{
			FCEPcm Try;
			Try.Channels = Out.Channels;
			Try.SampleRate = Out.SampleRate;
			if (DecodeWmaWith(Bytes, F, Make(uint16(Known)), Try, OutError) && Good(Try))
			{
				Out = MoveTemp(Try);
				return true;
			}
		}
		for (const uint16 Options : { 0x1F, 0x0F, 0x17, 0x07, 0x1D, 0x0D, 0x03, 0x01, 0x00 })
		{
			if (int32(Options) == Known) continue;
			FCEPcm Try;
			Try.Channels = Out.Channels;
			Try.SampleRate = Out.SampleRate;
			FString Error;
			if (DecodeWmaWith(Bytes, F, Make(Options), Try, Error) && Good(Try))
			{
				if (KnownWmaOptions.exchange(Options) != Options)
				{
					UE_LOG(LogCEWorld, Log, TEXT("Audio: xWMA decodes with encoder options 0x%02x"), Options);
				}
				Out = MoveTemp(Try);
				return true;
			}
			OutError = Error.IsEmpty() ? FString::Printf(TEXT("WMA decoded %d of %lld bytes"), Try.Samples.Num() * 2, Expected) : Error;
		}
		return false;
	}
#endif
}

bool CEAudio::Decode(TConstArrayView64<uint8> Bytes, FCEPcm& Out, FString& OutError)
{
	Out = FCEPcm();
	FAudioFile F;
	if (!CEData::ParseAudioFile(Bytes, F, OutError)) return false;
	Out.Channels = F.Channels;
	Out.SampleRate = int32(F.SampleRate);
	switch (F.Codec)
	{
	case FAudioFile::ECodec::Pcm:
	case FAudioFile::ECodec::Float: return DecodePcm(Bytes, F, Out, OutError);
	case FAudioFile::ECodec::AdpcmIma: return DecodeIma(Bytes, F, Out, OutError);
	case FAudioFile::ECodec::AdpcmMs: return DecodeMsAdpcm(Bytes, F, Out, OutError);
#if PLATFORM_WINDOWS
	case FAudioFile::ECodec::Wma2:
	case FAudioFile::ECodec::WmaPro: return DecodeWma(Bytes, F, Out, OutError);
#endif
	default:
		OutError = FString::Printf(TEXT("unsupported audio format 0x%04x"), F.FormatTag);
		return false;
	}
}
