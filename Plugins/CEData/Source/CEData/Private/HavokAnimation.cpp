// SPDX-License-Identifier: MIT
// Havok 2014 animation packfiles (64-bit): skeletons, bindings, root motion and spline-compressed tracks.
// Layouts: hkaSkeleton / hkaAnimation / hkaAnimationBinding member order as in Havok's public SDK headers, offsets
// checked against the game's files.
#include "CEData/HavokAnimation.h"
#include "HavokPackfile.h"
#include "HavokSplineDecoder.h"

using CEData::Havok::FPackfile;

namespace
{
	// hkaSkeleton (after hkReferencedObject's 16 bytes).
	constexpr int32 SkeletonName = 16, SkeletonParents = 24, SkeletonBones = 40, SkeletonPose = 56;
	constexpr int32 BoneSize = 16, QsTransformSize = 48;
	// hkaAnimation.
	constexpr int32 AnimType = 16, AnimDuration = 20, AnimTracks = 24, AnimFloatTracks = 28, AnimMotion = 32, AnimAnnotations = 40;
	constexpr int32 AnnotationTrackSize = 24, AnnotationSize = 16;
	enum EAnimType { Interleaved = 1, SplineCompressed = 3 };
	// hkaInterleavedUncompressedAnimation: its transforms (track-major per frame), then floats.
	constexpr int32 InterleavedTransforms = 56;
	// hkaAnimationBinding.
	constexpr int32 BindingSkeleton = 16, BindingAnimation = 24, BindingTrackToBone = 32, BindingBlendHint = 80;
	// hkaDefaultAnimatedReferenceFrame.
	constexpr int32 MotionDuration = 64, MotionSamples = 72;

	FTransform3f ReadQs(const FPackfile& P, int32 At)
	{
		const FQuat4f Rotation(P.Get<float>(At + 16), P.Get<float>(At + 20), P.Get<float>(At + 24), P.Get<float>(At + 28));
		return FTransform3f(Rotation.GetNormalized(), P.Vector(At), P.Vector(At + 32));
	}

	bool Open(TConstArrayView<uint8> Bytes, FPackfile& P, FString& OutError)
	{
		P.Bytes = Bytes;
		return P.Parse(OutError);
	}
}

bool CEData::DescribeHavokFile(TConstArrayView<uint8> Bytes, FHavokFileInfo& Out)
{
	Out = FHavokFileInfo();
	auto U32 = [&](int32 At) { uint32 V = 0; if (At + 4 <= Bytes.Num()) FMemory::Memcpy(&V, Bytes.GetData() + At, 4); return V; };
	if (U32(0) == 0x57E0E057u && U32(4) == 0x10C0C010u)
	{
		Out.Format = TEXT("packfile");
		Out.PointerSize = Bytes.Num() > 16 ? Bytes[16] : 0;
		if (Bytes.Num() >= 56)
		{
			const char* V = reinterpret_cast<const char*>(Bytes.GetData() + 40);
			Out.Version = FString(FCStringAnsi::Strnlen(V, 16), V);
		}
		FPackfile P;
		FString Error;
		if (Open(Bytes, P, Error))
		{
			TArray<int32> Objects;
			P.Classes.GetKeys(Objects);
			Objects.Sort();
			for (const int32 O : Objects) Out.Classes.Add(P.Classes[O]);
		}
		return true;
	}
	if ((U32(0) == 0xCAB00D1Eu && U32(4) == 0xD011FACEu) || (U32(0) == 0xD011FACEu))
	{
		Out.Format = TEXT("tagfile");
		return true;
	}
	if (Bytes.Num() >= 8 && FMemory::Memcmp(Bytes.GetData() + 4, "TAG0", 4) == 0)
	{
		Out.Format = TEXT("tag0");
		return true;
	}
	Out.Format = TEXT("unknown");
	return false;
}

bool CEData::ReadHavokSkeleton(TConstArrayView<uint8> Packfile, FHavokSkeleton& Out, FString& OutError)
{
	Out = FHavokSkeleton();
	FPackfile P;
	if (!Open(Packfile, P, OutError)) return false;
	const TArray<int32> Skeletons = P.ObjectsOf(TEXT("hkaSkeleton"));
	if (Skeletons.Num() == 0)
	{
		OutError = TEXT("no hkaSkeleton");
		return false;
	}
	const int32 S = Skeletons[0];
	Out.Name = P.String(S + SkeletonName);
	int32 NumBones = 0, NumParents = 0, NumPose = 0;
	const int32 Bones = P.ArrayData(S + SkeletonBones, NumBones);
	const int32 Parents = P.ArrayData(S + SkeletonParents, NumParents);
	const int32 Pose = P.ArrayData(S + SkeletonPose, NumPose);
	// Extra parent or pose entries past the bones are ignored: mods' edited skeletons have them (AAF Creature Resources'
	// super mutant: 101 bones, 102 parents), and the game plays them.
	if (Bones == INDEX_NONE || Parents == INDEX_NONE || Pose == INDEX_NONE || NumParents < NumBones || NumPose < NumBones)
	{
		OutError = FString::Printf(TEXT("skeleton arrays disagree (%d bones, %d parents, %d poses)"), NumBones, NumParents, NumPose);
		return false;
	}
	for (int32 b = 0; b < NumBones; ++b)
	{
		Out.Bones.Add(P.String(Bones + b * BoneSize));
		const int16 Parent = P.Get<int16>(Parents + b * 2);
		Out.Parents.Add(Parent >= 0 && Parent < b ? Parent : INDEX_NONE);
		Out.ReferencePose.Add(ReadQs(P, Pose + b * QsTransformSize));
	}
	return true;
}

bool CEData::ReadHavokAnimation(TConstArrayView<uint8> Packfile, FHavokAnimation& Out, FString& OutError)
{
	Out = FHavokAnimation();
	FPackfile P;
	if (!Open(Packfile, P, OutError)) return false;
	const TArray<int32> Bindings = P.ObjectsOf(TEXT("hkaAnimationBinding"));
	if (Bindings.Num() == 0)
	{
		OutError = TEXT("no hkaAnimationBinding");
		return false;
	}
	const int32 Binding = Bindings[0];
	const int32 Anim = P.Pointer(Binding + BindingAnimation);
	if (Anim == INDEX_NONE)
	{
		OutError = TEXT("binding has no animation");
		return false;
	}
	Out.SkeletonName = P.String(Binding + BindingSkeleton);
	Out.BlendHint = uint8(P.Get<int8>(Binding + BindingBlendHint));
	Out.bAdditive = Out.BlendHint != 0;
	Out.Duration = P.Get<float>(Anim + AnimDuration);
	Out.NumTracks = P.Get<int32>(Anim + AnimTracks);
	if (Out.NumTracks <= 0 || Out.NumTracks > 1024 || !(Out.Duration >= 0.f))
	{
		OutError = FString::Printf(TEXT("animation header out of range (%d tracks, %g s)"), Out.NumTracks, Out.Duration);
		return false;
	}
	int32 NumMapped = 0;
	const int32 TrackToBone = P.ArrayData(Binding + BindingTrackToBone, NumMapped);
	for (int32 t = 0; t < Out.NumTracks; ++t)
	{
		// No mapping: track i is bone i.
		Out.TrackToBone.Add(t < NumMapped && TrackToBone != INDEX_NONE ? P.Get<int16>(TrackToBone + t * 2) : t);
	}

	const int32 Type = P.Get<int32>(Anim + AnimType);
	const FString& Class = P.Class(Anim);
	if (Type == SplineCompressed || Class == TEXT("hkaSplineCompressedAnimation"))
	{
		if (!CEData::Havok::DecodeSpline(P, Anim, Out, OutError)) return false;
	}
	else if (Class == TEXT("hkaLosslessCompressedAnimation"))
	{
		if (!CEData::Havok::DecodeLossless(P, Anim, Out, OutError)) return false;
	}
	else if (Type == Interleaved || Class == TEXT("hkaInterleavedUncompressedAnimation"))
	{
		int32 NumTransforms = 0;
		const int32 Transforms = P.ArrayData(Anim + InterleavedTransforms, NumTransforms, 1 << 22);
		Out.NumFrames = NumTransforms / Out.NumTracks;
		if (Transforms == INDEX_NONE || Out.NumFrames == 0)
		{
			OutError = TEXT("interleaved animation has no transforms");
			return false;
		}
		for (int32 i = 0; i < Out.NumFrames * Out.NumTracks; ++i) Out.Frames.Add(ReadQs(P, Transforms + i * QsTransformSize));
		Out.FrameDuration = Out.NumFrames > 1 ? Out.Duration / float(Out.NumFrames - 1) : Out.Duration;
	}
	else
	{
		OutError = FString::Printf(TEXT("unsupported animation %s (type %d)"), *Class, Type);
		return false;
	}

	// Annotations (hkaAnimation::annotationTracks: name, then (time, text) entries), every track's, by time.
	int32 NumAnnotationTracks = 0;
	const int32 AnnotationTracks = P.ArrayData(Anim + AnimAnnotations, NumAnnotationTracks, 4096);
	for (int32 t = 0; AnnotationTracks != INDEX_NONE && t < NumAnnotationTracks; ++t)
	{
		int32 Count = 0;
		const int32 Entries = P.ArrayData(AnnotationTracks + t * AnnotationTrackSize + 8, Count, 1 << 16);
		for (int32 i = 0; Entries != INDEX_NONE && i < Count; ++i)
		{
			const FString Text = P.String(Entries + i * AnnotationSize + 8);
			if (!Text.IsEmpty()) Out.Annotations.Emplace(P.Get<float>(Entries + i * AnnotationSize), Text);
		}
	}
	Out.Annotations.StableSort([](const TPair<float, FString>& A, const TPair<float, FString>& B) { return A.Key < B.Key; });

	// Root motion, if any.
	const int32 Motion = P.Pointer(Anim + AnimMotion);
	if (Motion != INDEX_NONE && P.Class(Motion) == TEXT("hkaDefaultAnimatedReferenceFrame"))
	{
		int32 NumSamples = 0;
		const int32 Samples = P.ArrayData(Motion + MotionSamples, NumSamples, 1 << 20);
		for (int32 i = 0; Samples != INDEX_NONE && i < NumSamples; ++i)
		{
			const int32 At = Samples + i * 16;
			Out.RootMotion.Add(FVector4f(P.Get<float>(At), P.Get<float>(At + 4), P.Get<float>(At + 8), P.Get<float>(At + 12)));
		}
	}
	return true;
}
