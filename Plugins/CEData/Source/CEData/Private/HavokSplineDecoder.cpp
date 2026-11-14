// SPDX-License-Identifier: MIT
// hkaSplineCompressedAnimation: per block, a mask table (4 bytes a transform track: quantization types, then the
// translation / rotation / scale masks) then each track's translation, rotation and scale as static values or
// B-splines over the block's frames with quantized control points.
//
// Written from public descriptions: Havok's public SDK headers (member order, alignment, quantization ranges, span
// search) and the MIT-licensed ByroRedux decoder's notes; checked against the game's files (each block's data is
// consumed exactly, looping clips start and end on the same pose, poses match the skeleton's lengths).
#include "HavokSplineDecoder.h"
#include "HavokPackfile.h"

namespace
{
	using CEData::Havok::FPackfile;

	// hkaSplineCompressedAnimation members.
	constexpr int32 NumFramesAt = 56, NumBlocksAt = 60, MaxFramesPerBlockAt = 64, MaskSizeAt = 68, FrameDurationAt = 80;
	constexpr int32 BlockOffsetsAt = 88, DataAt = 152;

	enum ERotation : uint8 { Polar32, ThreeComp40, ThreeComp48, ThreeComp24, Straight16, Uncompressed };
	constexpr int32 QuatBytes[6] = { 4, 5, 6, 3, 2, 16 };
	constexpr int32 QuatAlign[6] = { 4, 1, 2, 1, 2, 4 };

	/** One channel (translation, rotation or scale) of a track in a block: constant, or a spline. */
	struct FCurve
	{
		bool bSpline = false;
		int32 Degree = 0;
		TArray<uint8> Knots;
		/** Control points (one when constant), 4 components (xyz, or a quaternion xyzw). */
		TArray<FVector4f> Points;

		FVector4f Evaluate(float U) const
		{
			if (!bSpline) return Points[0];
			const int32 N = Points.Num() - 1;
			const int32 P = Degree;
			int32 Span;
			if (U >= Knots[N + 1]) Span = N;
			else if (U <= Knots[0]) Span = P;
			else
			{
				int32 Low = P, High = N + 1, Mid = (Low + High) / 2;
				while (U < Knots[Mid] || U >= Knots[Mid + 1])
				{
					if (U < Knots[Mid]) High = Mid; else Low = Mid;
					Mid = (Low + High) / 2;
				}
				Span = Mid;
			}
			// de Boor.
			FVector4f D[4];
			for (int32 j = 0; j <= P; ++j) D[j] = Points[FMath::Clamp(j + Span - P, 0, N)];
			for (int32 r = 1; r <= P; ++r)
			{
				for (int32 j = P; j >= r; --j)
				{
					const int32 i = j + Span - P;
					const float Lo = Knots[FMath::Clamp(i, 0, Knots.Num() - 1)];
					const float Hi = Knots[FMath::Clamp(i + P - r + 1, 0, Knots.Num() - 1)];
					const float A = Hi > Lo ? (U - Lo) / (Hi - Lo) : 0.f;
					D[j] = D[j - 1] * (1.f - A) + D[j] * A;
				}
			}
			return D[P];
		}
	};

	/** Reads a block's track data (offsets from the start of the data array, which alignment is measured from). */
	struct FSplineReader
	{
		const uint8* Data = nullptr;
		int32 Size = 0;
		int32 At = 0;
		bool bOverrun = false;

		void Align(int32 N) { At = (At + N - 1) / N * N; }
		template <typename T>
		T Read()
		{
			T Value{};
			if (At < 0 || At + int32(sizeof(T)) > Size) { bOverrun = true; At += sizeof(T); return Value; }
			FMemory::Memcpy(&Value, Data + At, sizeof(T));
			At += sizeof(T);
			return Value;
		}

		bool SplineHeader(FCurve& Curve)
		{
			const int32 N = Read<uint16>();
			Curve.Degree = Read<uint8>();
			if (Curve.Degree < 1 || Curve.Degree > 3 || N + 1 > 256) { bOverrun = true; return false; }
			for (int32 k = 0; k < N + Curve.Degree + 2; ++k) Curve.Knots.Add(Read<uint8>());
			Curve.Points.SetNum(N + 1);
			Curve.bSpline = true;
			return true;
		}

		/** Translation or scale: Quantization 0 = 8-bit control points, 1 = 16-bit. */
		FCurve Vector(uint8 Mask, uint8 Quantization, const FVector4f& Identity)
		{
			FCurve Curve;
			Align(4);
			FVector4f Static = Identity;
			if ((Mask & 0x70) == 0)
			{
				for (int32 i = 0; i < 3; ++i) if (Mask & (1 << i)) Static[i] = Read<float>();
				Curve.Points.Add(Static);
				return Curve;
			}
			if (!SplineHeader(Curve)) return Curve;
			Align(4);
			float Min[3] = {}, Max[3] = {};
			for (int32 i = 0; i < 3; ++i)
			{
				if (Mask & (0x10 << i)) { Min[i] = Read<float>(); Max[i] = Read<float>(); }
				else if (Mask & (1 << i)) Static[i] = Read<float>();
			}
			for (FVector4f& Point : Curve.Points)
			{
				Point = Static;
				for (int32 i = 0; i < 3; ++i)
				{
					if (!(Mask & (0x10 << i))) continue;
					const float Q = Quantization == 0 ? Read<uint8>() / 255.f : Read<uint16>() / 65535.f;
					Point[i] = Min[i] + Q * (Max[i] - Min[i]);
				}
			}
			Align(4);
			return Curve;
		}

		FVector4f Quaternion(uint8 Type)
		{
			// "Smallest three": three components in ascending slot order, the largest rebuilt from unit length.
			auto Finish = [](float C[3], int32 Missing, bool bNegative)
			{
				const float Largest = FMath::Sqrt(FMath::Max(0.f, 1.f - C[0] * C[0] - C[1] * C[1] - C[2] * C[2])) * (bNegative ? -1.f : 1.f);
				FVector4f Q;
				for (int32 i = 0, c = 0; i < 4; ++i) Q[i] = i == Missing ? Largest : C[c++];
				return Q;
			};
			constexpr float InvSqrt2 = 0.70710678f;
			switch (Type)
			{
			case ThreeComp40:
			{
				uint64 V = 0;
				for (int32 b = 0; b < 5; ++b) V |= uint64(Read<uint8>()) << (8 * b);
				float C[3];
				for (int32 i = 0; i < 3; ++i) C[i] = (float(int32((V >> (12 * i)) & 0xFFF)) - 2047.f) / 2047.f * InvSqrt2;
				return Finish(C, int32((V >> 36) & 3), ((V >> 38) & 1) != 0);
			}
			case ThreeComp48:
			{
				const uint16 W[3] = { Read<uint16>(), Read<uint16>(), Read<uint16>() };
				float C[3];
				for (int32 i = 0; i < 3; ++i) C[i] = (float(W[i] & 0x7FFF) - 16383.f) / 16383.f * InvSqrt2;
				return Finish(C, (W[0] >> 15) | ((W[1] >> 15) << 1), (W[2] >> 15) != 0);
			}
			case Uncompressed:
			{
				FVector4f Q;
				for (int32 i = 0; i < 4; ++i) Q[i] = Read<float>();
				return Q;
			}
			default:
				bOverrun = true; // formats the game's files don't use (see DecodeSpline)
				return FVector4f(0, 0, 0, 1);
			}
		}

		FCurve Rotation(uint8 Mask, uint8 Type)
		{
			FCurve Curve;
			if (Mask & 0xF0)
			{
				if (!SplineHeader(Curve)) return Curve;
				Align(QuatAlign[Type]);
				for (FVector4f& Point : Curve.Points) Point = Quaternion(Type);
				Align(4);
			}
			else if (Mask & 0x0F)
			{
				Align(QuatAlign[Type]);
				Curve.Points.Add(Quaternion(Type));
			}
			else
			{
				Curve.Points.Add(FVector4f(0, 0, 0, 1));
			}
			return Curve;
		}
	};
}

bool CEData::Havok::DecodeSpline(const FPackfile& P, int32 Anim, FHavokAnimation& Out, FString& OutError)
{
	const int32 NumTracks = Out.NumTracks;
	const int32 NumFrames = P.Get<int32>(Anim + NumFramesAt);
	const int32 NumBlocks = P.Get<int32>(Anim + NumBlocksAt);
	const int32 MaxFrames = P.Get<int32>(Anim + MaxFramesPerBlockAt);
	const int32 MaskSize = P.Get<int32>(Anim + MaskSizeAt);
	const float FrameDuration = P.Get<float>(Anim + FrameDurationAt);
	int32 NumOffsets = 0, DataSize = 0;
	const int32 Offsets = P.ArrayData(Anim + BlockOffsetsAt, NumOffsets, 1 << 16);
	const int32 Data = P.ArrayData(Anim + DataAt, DataSize, 1 << 28);
	// Some modded clips claim one more track than their mask table holds (the extra track has no data): trust the table.
	if (MaskSize >= 4 && MaskSize < 4 * NumTracks)
	{
		Out.NumTracks = MaskSize / 4;
		Out.TrackToBone.SetNum(Out.NumTracks);
		return DecodeSpline(P, Anim, Out, OutError);
	}
	if (NumFrames <= 0 || NumFrames > 1 << 20 || NumBlocks <= 0 || NumOffsets < NumBlocks || MaxFrames < 2 || MaxFrames > 256
		|| MaskSize < 4 * NumTracks || Data == INDEX_NONE || Offsets == INDEX_NONE || int64(Data) + DataSize > P.DataSize)
	{
		OutError = FString::Printf(TEXT("spline header out of range (%d frames, %d blocks, %d per block)"), NumFrames, NumBlocks, MaxFrames);
		return false;
	}
	Out.NumFrames = NumFrames;
	Out.FrameDuration = FrameDuration > 0.f ? FrameDuration : (NumFrames > 1 ? Out.Duration / float(NumFrames - 1) : 1.f / 30.f);
	Out.Frames.SetNum(NumFrames * NumTracks);

	FSplineReader R;
	R.Data = P.Bytes.GetData() + P.DataStart + Data;
	R.Size = DataSize;
	TArray<FCurve> Curves;
	for (int32 Block = 0; Block < NumBlocks; ++Block)
	{
		const int32 Start = int32(P.Get<uint32>(Offsets + Block * 4));
		if (Start < 0 || Start + MaskSize > DataSize)
		{
			OutError = FString::Printf(TEXT("block %d out of range"), Block);
			return false;
		}
		R.At = Start + MaskSize;
		Curves.Reset();
		for (int32 t = 0; t < NumTracks; ++t)
		{
			const uint8* Mask = R.Data + Start + t * 4;
			const uint8 Types = Mask[0];
			const uint8 RotationType = (Types >> 2) & 0xF;
			if (RotationType > Uncompressed || (RotationType != ThreeComp40 && RotationType != ThreeComp48 && RotationType != Uncompressed && Mask[2] != 0))
			{
				OutError = FString::Printf(TEXT("track %d: rotation format %d not supported"), t, RotationType);
				return false;
			}
			Curves.Add(R.Vector(Mask[1], Types & 3, FVector4f(0, 0, 0, 0)));
			Curves.Add(R.Rotation(Mask[2], RotationType));
			Curves.Add(R.Vector(Mask[3], (Types >> 6) & 3, FVector4f(1, 1, 1, 0)));
		}
		if (R.bOverrun)
		{
			OutError = FString::Printf(TEXT("block %d: track data runs past the end"), Block);
			return false;
		}
		// Blocks share their boundary frame.
		const int32 First = Block * (MaxFrames - 1);
		for (int32 Local = 0; Local < MaxFrames && First + Local < NumFrames; ++Local)
		{
			for (int32 t = 0; t < NumTracks; ++t)
			{
				const FVector4f T = Curves[t * 3].Evaluate(float(Local));
				const FVector4f Q = Curves[t * 3 + 1].Evaluate(float(Local));
				const FVector4f S = Curves[t * 3 + 2].Evaluate(float(Local));
				FQuat4f Rotation(Q.X, Q.Y, Q.Z, Q.W);
				Rotation = Rotation.SizeSquared() > 1e-8f ? Rotation.GetNormalized() : FQuat4f::Identity;
				Out.Frames[(First + Local) * NumTracks + t] = FTransform3f(Rotation, FVector3f(T.X, T.Y, T.Z), FVector3f(S.X, S.Y, S.Z));
			}
		}
	}
	return true;
}

// hkaLosslessCompressedAnimation (Havok 2014): every channel's values stored exactly. Layout worked out from the game's
// and mods' files (no public description): after hkaAnimation, three channels (translation, rotation, scale) of three
// arrays each - animated values (frame by frame: every animated value of frame 0, then frame 1...), constant values,
// and per track an entry per component - then float tracks and the frame count. An entry is (index << 2) | kind:
// kind 0 the identity, 1 the constant at index, 2 the animated value at index. Translation and scale entries are four
// uint16 (x, y, z, unused) indexing floats; rotation entries one uint16 indexing quaternions.
bool CEData::Havok::DecodeLossless(const FPackfile& P, int32 Anim, FHavokAnimation& Out, FString& OutError)
{
	constexpr int32 TAnimated = 56, TConstant = 72, TEntries = 88, RAnimated = 104, RConstant = 120, REntries = 136;
	constexpr int32 SAnimated = 152, SConstant = 168, SEntries = 184, LosslessFramesAt = 216;
	const int32 NumTracks = Out.NumTracks;
	const int32 NumFrames = P.Get<int32>(Anim + LosslessFramesAt);
	if (NumFrames <= 0 || NumFrames > 1 << 20)
	{
		OutError = FString::Printf(TEXT("lossless frame count out of range (%d)"), NumFrames);
		return false;
	}
	struct FArray { int32 At = INDEX_NONE; int32 Num = 0; };
	auto Array = [&](int32 Field) { FArray A; A.At = P.ArrayData(Anim + Field, A.Num, 1 << 28); if (A.At == INDEX_NONE) A.Num = 0; return A; };
	const FArray TA = Array(TAnimated), TC = Array(TConstant), TE = Array(TEntries);
	const FArray RA = Array(RAnimated), RC = Array(RConstant), RE = Array(REntries);
	const FArray SA = Array(SAnimated), SC = Array(SConstant), SE = Array(SEntries);
	for (const FArray* E : { &TE, &RE, &SE })
	{
		if (E->Num < NumTracks)
		{
			OutError = FString::Printf(TEXT("lossless: %d track entries for %d tracks"), E->Num, NumTracks);
			return false;
		}
	}
	// Animated values per frame: the animated array's size over the frame count (some files keep spare values a frame,
	// so counting the entries that say "animated" isn't enough).
	const int32 TPerFrame = TA.Num / NumFrames, RPerFrame = RA.Num / NumFrames, SPerFrame = SA.Num / NumFrames;
	bool bBad = false;
	auto Scalar = [&](uint16 Entry, const FArray& Animated, const FArray& Constant, int32 PerFrame, int32 Frame, float Identity)
	{
		const int32 Index = Entry >> 2;
		switch (Entry & 3)
		{
		case 0: return Identity;
		case 1: if (Index < Constant.Num) return P.Get<float>(Constant.At + Index * 4); break;
		case 2: if (Index < PerFrame) return P.Get<float>(Animated.At + (Frame * PerFrame + Index) * 4); break;
		}
		bBad = true;
		return Identity;
	};
	auto Quat = [&](uint16 Entry, int32 Frame)
	{
		const int32 Index = Entry >> 2;
		int32 At = INDEX_NONE;
		switch (Entry & 3)
		{
		case 0: return FQuat4f::Identity;
		case 1: if (Index < RC.Num) At = RC.At + Index * 16; break;
		case 2: if (Index < RPerFrame) At = RA.At + (Frame * RPerFrame + Index) * 16; break;
		}
		if (At == INDEX_NONE) { bBad = true; return FQuat4f::Identity; }
		const FQuat4f Q(P.Get<float>(At), P.Get<float>(At + 4), P.Get<float>(At + 8), P.Get<float>(At + 12));
		return Q.SizeSquared() > 1e-8f ? Q.GetNormalized() : FQuat4f::Identity;
	};
	Out.NumFrames = NumFrames;
	Out.FrameDuration = NumFrames > 1 ? Out.Duration / float(NumFrames - 1) : 1.f / 30.f;
	Out.Frames.SetNum(NumFrames * NumTracks);
	for (int32 f = 0; f < NumFrames; ++f)
	{
		for (int32 t = 0; t < NumTracks; ++t)
		{
			FVector3f T, S;
			for (int32 c = 0; c < 3; ++c)
			{
				T[c] = Scalar(P.Get<uint16>(TE.At + t * 8 + c * 2), TA, TC, TPerFrame, f, 0.f);
				S[c] = Scalar(P.Get<uint16>(SE.At + t * 8 + c * 2), SA, SC, SPerFrame, f, 1.f);
			}
			Out.Frames[f * NumTracks + t] = FTransform3f(Quat(P.Get<uint16>(RE.At + t * 2), f), T, S);
		}
	}
	if (bBad)
	{
		OutError = TEXT("lossless: a track entry points past its values");
		return false;
	}
	return true;
}
