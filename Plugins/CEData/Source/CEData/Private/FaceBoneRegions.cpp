// SPDX-License-Identifier: MIT
#include "CEData/FaceBoneRegions.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace
{
	FVector3f Vec(const TSharedPtr<FJsonObject>& Parent, const TCHAR* Group, const TCHAR* Field)
	{
		const TSharedPtr<FJsonObject>* G = nullptr;
		const TSharedPtr<FJsonObject>* F = nullptr;
		if (!Parent || !Parent->TryGetObjectField(Group, G) || !(*G)->TryGetObjectField(Field, F)) return FVector3f::ZeroVector;
		double X = 0, Y = 0, Z = 0;
		(*F)->TryGetNumberField(TEXT("x"), X);
		(*F)->TryGetNumberField(TEXT("y"), Y);
		(*F)->TryGetNumberField(TEXT("z"), Z);
		return FVector3f(float(X), float(Y), float(Z));
	}

	/** v * Max for v > 0, -v * Min for v < 0, per axis. */
	FVector3f Ranged(const FVector3f& V, const FVector3f& Min, const FVector3f& Max)
	{
		auto One = [](float v, float Lo, float Hi) { return v >= 0.f ? v * Hi : -v * Lo; };
		return FVector3f(One(V.X, Min.X, Max.X), One(V.Y, Min.Y, Max.Y), One(V.Z, Min.Z, Max.Z));
	}
}

bool CEData::ParseFaceRegions(const FString& Json, TArray<FFaceRegion>& Out, FString& OutError)
{
	Out.Reset();
	TArray<TSharedPtr<FJsonValue>> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
	if (!FJsonSerializer::Deserialize(Reader, Root))
	{
		OutError = TEXT("not a JSON array");
		return false;
	}
	for (const TSharedPtr<FJsonValue>& Item : Root)
	{
		const TSharedPtr<FJsonObject> R = Item ? Item->AsObject() : nullptr;
		if (!R) continue;
		FFaceRegion& Region = Out.AddDefaulted_GetRef();
		double Id = 0;
		R->TryGetNumberField(TEXT("ID"), Id);
		Region.Id = uint32(int64(Id));
		R->TryGetStringField(TEXT("Name"), Region.Name);
		R->TryGetBoolField(TEXT("IsNeckRegion"), Region.bNeck);
		R->TryGetStringField(TEXT("AssociatedMorphGroup"), Region.MorphGroup);
		R->TryGetStringField(TEXT("AssociatedHeadPartType"), Region.HeadPartType);
		R->TryGetStringField(TEXT("AssociatedTintGroup"), Region.TintGroup);
		const TArray<TSharedPtr<FJsonValue>>* Sliders = nullptr;
		if (R->TryGetArrayField(TEXT("AssociatedMorphSliders"), Sliders))
		{
			for (const TSharedPtr<FJsonValue>& S : *Sliders) if (S) Region.MorphSliders.Add(uint32(int64(S->AsNumber())));
		}
		const TArray<TSharedPtr<FJsonValue>>* Bones = nullptr;
		if (!R->TryGetArrayField(TEXT("BonesA"), Bones)) continue;
		for (const TSharedPtr<FJsonValue>& B : *Bones)
		{
			const TSharedPtr<FJsonObject> O = B ? B->AsObject() : nullptr;
			FString Name;
			if (!O || !O->TryGetStringField(TEXT("Bone"), Name)) continue;
			FFaceRegionBone& Bone = Region.Bones.AddDefaulted_GetRef();
			Bone.Bone = FName(*Name);
			Bone.MinPosition = Vec(O, TEXT("Minima"), TEXT("Position"));
			Bone.MaxPosition = Vec(O, TEXT("Maxima"), TEXT("Position"));
			Bone.MinRotation = Vec(O, TEXT("Minima"), TEXT("Rotation"));
			Bone.MaxRotation = Vec(O, TEXT("Maxima"), TEXT("Rotation"));
			Bone.MinScale = Vec(O, TEXT("Minima"), TEXT("Scale"));
			Bone.MaxScale = Vec(O, TEXT("Maxima"), TEXT("Scale"));
		}
	}
	return true;
}

FString CEData::FaceRegionsPath(const FString& RaceEditorId, bool bFemale)
{
	return FString::Printf(TEXT("meshes/actors/character/characterassets/%sfacialboneregions%s.txt"), *RaceEditorId.ToLower(), bFemale ? TEXT("female") : TEXT("male"));
}

TArray<FFaceBoneOffset> CEData::FaceBoneOffsets(TConstArrayView<FFaceRegion> Regions, TConstArrayView<FFaceRegionValue> Values)
{
	TArray<FFaceBoneOffset> Out;
	for (const FFaceRegionValue& V : Values)
	{
		const FFaceRegion* Region = Regions.FindByPredicate([&](const FFaceRegion& R) { return R.Id == V.Id; });
		if (!Region) continue;
		for (const FFaceRegionBone& B : Region->Bones)
		{
			FFaceBoneOffset* O = Out.FindByPredicate([&](const FFaceBoneOffset& X) { return X.Bone == B.Bone; });
			if (!O) { O = &Out.AddDefaulted_GetRef(); O->Bone = B.Bone; }
			O->Translation += Ranged(V.Position, B.MinPosition, B.MaxPosition);
			O->RotationDegrees += Ranged(V.Rotation, B.MinRotation, B.MaxRotation);
			O->Scale += Ranged(FVector3f(V.Scale), B.MinScale, B.MaxScale);
		}
	}
	Out.RemoveAll([](const FFaceBoneOffset& O) { return O.Translation.IsNearlyZero() && O.RotationDegrees.IsNearlyZero() && O.Scale.IsNearlyZero(); });
	return Out;
}
