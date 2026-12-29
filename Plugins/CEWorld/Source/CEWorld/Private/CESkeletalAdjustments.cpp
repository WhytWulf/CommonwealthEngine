// SPDX-License-Identifier: MIT
#include "CEWorld/CESkeletalAdjustments.h"
#include "CEWorld/CECoordinates.h"
#include "Dom/JsonObject.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

bool FCESafTransform::IsIdentity() const
{
	return Position.IsNearlyZero(1e-4f) && FMath::IsNearlyZero(Yaw, 1e-3f) && FMath::IsNearlyZero(Pitch, 1e-3f) && FMath::IsNearlyZero(Roll, 1e-3f)
		&& FMath::IsNearlyEqual(Scale, 1.f, 1e-4f);
}

FTransform3f FCESafTransform::ToBoneOffset(float Weight) const
{
	// Game space (right-handed): roll about X, pitch about Y, yaw about Z, in that order; then mirrored in Y as the
	// skeletons are (CECoordinates.h: rotations about X and Z reverse).
	const FQuat4f Game = FQuat4f(FVector3f::UnitZ(), FMath::DegreesToRadians(Yaw * Weight)) * FQuat4f(FVector3f::UnitY(), FMath::DegreesToRadians(Pitch * Weight))
		* FQuat4f(FVector3f::UnitX(), FMath::DegreesToRadians(Roll * Weight));
	const FQuat4f Unreal(-Game.X, Game.Y, -Game.Z, Game.W);
	const FVector3f Move = FVector3f(CEWorld::ToUnrealPosition(Position * Weight));
	const float S = FMath::Max(1.f + (Scale - 1.f) * Weight, 0.001f);
	return FTransform3f(Unreal.GetNormalized(), Move, FVector3f(S));
}

const FCESafTransform* FCESafAdjustment::Find(const FString& Node) const
{
	for (const TPair<FString, FCESafTransform>& N : Nodes) if (N.Key.Equals(Node, ESearchCase::IgnoreCase)) return &N.Value;
	return nullptr;
}

void FCESafAdjustment::Set(const FString& Node, const FCESafTransform& T)
{
	for (TPair<FString, FCESafTransform>& N : Nodes) if (N.Key.Equals(Node, ESearchCase::IgnoreCase)) { N.Value = T; return; }
	Nodes.Emplace(Node, T);
}

void FCESafAdjustment::Reset(const FString& Node)
{
	Nodes.RemoveAll([&](const TPair<FString, FCESafTransform>& N) { return N.Key.Equals(Node, ESearchCase::IgnoreCase); });
}

FCESafAdjustment* FCESafActor::Find(int32 Handle)
{
	return Adjustments.FindByPredicate([Handle](const FCESafAdjustment& A) { return A.Handle == Handle; });
}

const FCESafAdjustment* FCESafActor::Find(int32 Handle) const
{
	return Adjustments.FindByPredicate([Handle](const FCESafAdjustment& A) { return A.Handle == Handle; });
}

TArray<TPair<FName, FTransform3f>> FCESafActor::BoneOffsets() const
{
	TArray<TPair<FName, FTransform3f>> Out;
	for (const FCESafAdjustment& A : Adjustments)
	{
		if (FMath::IsNearlyZero(A.Scale)) continue;
		for (const TPair<FString, FCESafTransform>& N : A.Nodes)
		{
			if (!N.Value.IsIdentity()) Out.Emplace(FName(*N.Key), N.Value.ToBoneOffset(A.Scale));
		}
	}
	return Out;
}

namespace
{
	float Number(const TSharedPtr<FJsonObject>& O, const TCHAR* Field, float Default)
	{
		const TSharedPtr<FJsonValue> V = O->TryGetField(Field);
		if (!V.IsValid()) return Default;
		if (V->Type == EJson::Number) return float(V->AsNumber());
		if (V->Type == EJson::String)
		{
			const FString S = V->AsString().TrimStartAndEnd();
			return S.IsNumeric() || S.StartsWith(TEXT("-")) || S.StartsWith(TEXT(".")) ? FCString::Atof(*S) : Default;
		}
		return Default;
	}

	bool ReadNodes(const TSharedPtr<FJsonObject>& Object, TArray<TPair<FString, FCESafTransform>>& Out)
	{
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : Object->Values)
		{
			const TSharedPtr<FJsonObject>* T = nullptr;
			if (!Field.Value.IsValid() || !Field.Value->TryGetObject(T) || !T || !T->IsValid()) continue;
			FCESafTransform X;
			X.Position = FVector3f(Number(*T, TEXT("x"), 0.f), Number(*T, TEXT("y"), 0.f), Number(*T, TEXT("z"), 0.f));
			X.Yaw = Number(*T, TEXT("yaw"), 0.f);
			X.Pitch = Number(*T, TEXT("pitch"), 0.f);
			X.Roll = Number(*T, TEXT("roll"), 0.f);
			X.Scale = Number(*T, TEXT("scale"), 1.f);
			Out.Emplace(Field.Key, X);
		}
		return true;
	}
}

bool CESaf::Parse(const FString& Json, FString& OutName, TArray<TPair<FString, FCESafTransform>>& OutNodes)
{
	OutName.Reset();
	OutNodes.Reset();
	TSharedPtr<FJsonObject> Root;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid()) return false;
	const TSharedPtr<FJsonObject>* Transforms = nullptr;
	if (Root->TryGetObjectField(TEXT("transforms"), Transforms) && Transforms && Transforms->IsValid())
	{
		Root->TryGetStringField(TEXT("name"), OutName);
		return ReadNodes(*Transforms, OutNodes);
	}
	return ReadNodes(Root, OutNodes);
}

FString CESaf::Write(const FString& Name, TConstArrayView<TPair<FString, FCESafTransform>> Nodes, const TCHAR* Type)
{
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("name"), Name);
	Root->SetNumberField(TEXT("version"), 1);
	if (Type && *Type) Root->SetStringField(TEXT("type"), Type);
	TSharedRef<FJsonObject> Transforms = MakeShared<FJsonObject>();
	for (const TPair<FString, FCESafTransform>& N : Nodes)
	{
		TSharedRef<FJsonObject> T = MakeShared<FJsonObject>();
		T->SetNumberField(TEXT("x"), N.Value.Position.X);
		T->SetNumberField(TEXT("y"), N.Value.Position.Y);
		T->SetNumberField(TEXT("z"), N.Value.Position.Z);
		T->SetNumberField(TEXT("yaw"), N.Value.Yaw);
		T->SetNumberField(TEXT("pitch"), N.Value.Pitch);
		T->SetNumberField(TEXT("roll"), N.Value.Roll);
		T->SetNumberField(TEXT("scale"), N.Value.Scale);
		Transforms->SetObjectField(N.Key, T);
	}
	Root->SetObjectField(TEXT("transforms"), Transforms);
	FString Out;
	FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Out));
	return Out;
}

FString CESaf::AdjustmentPath(const FString& Name, const TCHAR* Folder)
{
	FString Clean = Name.TrimStartAndEnd().Replace(TEXT("\\"), TEXT("/"));
	while (Clean.StartsWith(TEXT("/"))) Clean.RightChopInline(1);
	if (!Clean.EndsWith(TEXT(".json"), ESearchCase::IgnoreCase)) Clean += TEXT(".json");
	return FString::Printf(TEXT("f4se/plugins/saf/%s/%s"), Folder, *Clean).ToLower();
}

bool CESaf::IsSafeName(const FString& Name)
{
	const FString N = Name.TrimStartAndEnd().Replace(TEXT("\\"), TEXT("/"));
	if (N.IsEmpty() || N.StartsWith(TEXT("/")) || !FPaths::IsRelative(N)) return false;
	for (const TCHAR Ch : N)
	{
		if (Ch < 32 || Ch == TEXT(':') || Ch == TEXT('*') || Ch == TEXT('?') || Ch == TEXT('"') || Ch == TEXT('<') || Ch == TEXT('>') || Ch == TEXT('|')) return false;
	}
	TArray<FString> Parts;
	N.ParseIntoArray(Parts, TEXT("/"), true);
	for (const FString& Part : Parts) if (Part.TrimStartAndEnd() == TEXT("..") || Part.TrimStartAndEnd() == TEXT(".")) return false;
	return Parts.Num() > 0;
}

FString CESaf::SavedFilePath(const FString& SavedRoot, const FString& Name, const TCHAR* Folder)
{
	if (!IsSafeName(Name)) return FString();
	// AdjustmentPath's spelling without its "f4se/plugins/saf/" (17 characters), as a full path with ".." collapsed.
	const FString Path = FPaths::ConvertRelativePathToFull(FPaths::Combine(SavedRoot, AdjustmentPath(Name, Folder).RightChop(17)));
	return IsSavedFile(SavedRoot, Path, Folder) ? Path : FString();
}

bool CESaf::IsSavedFile(const FString& SavedRoot, const FString& Path, const TCHAR* Folder)
{
	if (Path.TrimStartAndEnd().IsEmpty() || SavedRoot.IsEmpty()) return false;
	// (Both made full, ".." collapsed, then compared: case-insensitive on Windows.)
	const FString Dir = FPaths::ConvertRelativePathToFull(FPaths::Combine(SavedRoot, FString(Folder).ToLower()));
	const FString File = FPaths::ConvertRelativePathToFull(Path);
	return File.Len() > Dir.Len() + 1 && FPaths::IsUnderDirectory(File, Dir);
}
