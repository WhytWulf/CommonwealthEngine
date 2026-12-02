// SPDX-License-Identifier: MIT
#include "CEData/LandRecords.h"
#include "CEData/DataPath.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"

using CEData::MakeTag;

bool CEData::DecodeLand(const FRecordData& R, FLandData& Out)
{
	Out = FLandData();
	if (R.Type != MakeTag("LAND"))
	{
		return false;
	}
	constexpr int32 N = FLandData::Size;

	// VHGT: a starting height, then one signed step per point; each row starts from the previous row's
	// first point. All in units of 8.
	const TConstArrayView<uint8> Height = R.Get(MakeTag("VHGT"));
	if (Height.Num() >= 4 + N * N)
	{
		float Offset = 0.f;
		FMemory::Memcpy(&Offset, Height.GetData(), 4);
		const int8* Steps = reinterpret_cast<const int8*>(Height.GetData() + 4);
		Out.Heights.SetNumUninitialized(N * N);
		float RowStart = Offset;
		for (int32 Row = 0; Row < N; ++Row)
		{
			RowStart += Steps[Row * N];
			float Value = RowStart;
			Out.Heights[Row * N] = Value * 8.f;
			for (int32 Col = 1; Col < N; ++Col)
			{
				Value += Steps[Row * N + Col];
				Out.Heights[Row * N + Col] = Value * 8.f;
			}
		}
	}

	const TConstArrayView<uint8> Color = R.Get(MakeTag("VCLR"));
	if (Color.Num() >= N * N * 3)
	{
		Out.Colors.SetNumUninitialized(N * N);
		for (int32 i = 0; i < N * N; ++i)
		{
			Out.Colors[i] = FColor(Color[i * 3], Color[i * 3 + 1], Color[i * 3 + 2], 255);
		}
	}

	// Textures: BTXT (base) and ATXT (layer) headers in field order; each ATXT's opacities follow in a VTXT.
	FLandData::FLayer* Current = nullptr;
	for (const FRecordData::FField& Field : R.Fields)
	{
		const uint8* Bytes = R.Data.GetData() + Field.Offset;
		if ((Field.Tag == MakeTag("BTXT") || Field.Tag == MakeTag("ATXT")) && Field.Size >= 8)
		{
			uint32 FormId = 0;
			FMemory::Memcpy(&FormId, Bytes, 4);
			const uint8 Quadrant = Bytes[4];
			uint16 Layer = 0;
			FMemory::Memcpy(&Layer, Bytes + 6, 2);
			Current = nullptr;
			if (Quadrant > 3)
			{
				continue;
			}
			if (Field.Tag == MakeTag("BTXT"))
			{
				Out.Quadrants[Quadrant].Base = R.ResolveFormId(FormId);
			}
			else
			{
				Current = &Out.Quadrants[Quadrant].Layers.AddDefaulted_GetRef();
				Current->Texture = R.ResolveFormId(FormId);
				Current->Index = Layer;
				Current->Weights.SetNumZeroed(FLandData::QuadrantSize * FLandData::QuadrantSize);
			}
		}
		else if (Field.Tag == MakeTag("VTXT") && Current)
		{
			for (int32 At = 0; At + 8 <= Field.Size; At += 8)
			{
				uint16 Position = 0;
				float Opacity = 0.f;
				FMemory::Memcpy(&Position, Bytes + At, 2);
				FMemory::Memcpy(&Opacity, Bytes + At + 4, 4);
				if (Current->Weights.IsValidIndex(Position))
				{
					Current->Weights[Position] = FMath::Clamp(Opacity, 0.f, 1.f);
				}
			}
		}
	}
	for (FLandData::FQuadrant& Q : Out.Quadrants)
	{
		Q.Layers.StableSort([](const FLandData::FLayer& A, const FLandData::FLayer& B) { return A.Index < B.Index; });
	}
	return true;
}

bool CEData::ReadLandTexture(const FFormDatabase& Database, const FFormKey& LandTexture, FLandTexture& Out, FString& OutError)
{
	Out = FLandTexture();
	Out.Form = LandTexture;
	FRecordData Ltex;
	if (!Database.Read(LandTexture, Ltex, OutError) || Ltex.Type != MakeTag("LTEX"))
	{
		return false;
	}
	Out.EditorId = Ltex.GetString(MakeTag("EDID"));
	FRecordData Set;
	if (!Database.Read(Ltex.GetFormKey(MakeTag("TNAM")), Set, OutError) || Set.Type != MakeTag("TXST"))
	{
		return false;
	}
	auto Texture = [&](uint32 Tag)
	{
		const FString Path = Set.GetString(Tag);
		if (Path.IsEmpty())
		{
			return FString();
		}
		const FString Normalized = NormalizeDataPath(Path);
		return Normalized.StartsWith(TEXT("textures/")) ? Normalized : TEXT("textures/") + Normalized;
	};
	Out.Diffuse = Texture(MakeTag("TX00"));
	Out.Normal = Texture(MakeTag("TX01"));
	Out.Specular = Texture(MakeTag("TX07"));
	const FString Material = Set.GetString(MakeTag("MNAM"));
	if (!Material.IsEmpty())
	{
		const FString Normalized = NormalizeDataPath(Material);
		Out.Material = Normalized.StartsWith(TEXT("materials/")) ? Normalized : TEXT("materials/") + Normalized;
	}
	return true;
}

TArray<float> CEData::WaterDepths(const FLandData& Land, float WaterHeight, float DefaultHeight)
{
	constexpr int32 Count = FLandData::Size * FLandData::Size;
	TArray<float> Out;
	Out.SetNumUninitialized(Count);
	const bool bHeights = Land.Heights.Num() == Count;
	for (int32 i = 0; i < Count; ++i)
	{
		Out[i] = WaterHeight - (bHeights ? Land.Heights[i] : DefaultHeight);
	}
	return Out;
}

bool CEData::IsWaterQuadWet(const TArray<float>& Depths, int32 Row, int32 Column, float Margin)
{
	constexpr int32 N = FLandData::Size;
	if (Depths.Num() != N * N || Row < 0 || Column < 0 || Row >= N - 1 || Column >= N - 1)
	{
		return false;
	}
	const int32 i = Row * N + Column;
	return FMath::Max(FMath::Max(Depths[i], Depths[i + 1]), FMath::Max(Depths[i + N], Depths[i + N + 1])) > -Margin;
}

bool CEData::DecodeGrass(const FRecordData& R, FGrassInfo& Out)
{
	if (R.Type != MakeTag("GRAS")) return false;
	Out = FGrassInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	const FString Model = R.GetString(MakeTag("MODL"));
	Out.Model = Model.IsEmpty() ? FString() : MeshDataPath(Model);
	int16 B[6] = { 0, 0, 0, 0, 0, 0 };
	for (int32 i = 0; i < 6; ++i) R.Read(MakeTag("OBND"), i * 2, B[i]);
	Out.BoundsMin = FVector3f(B[0], B[1], B[2]);
	Out.BoundsMax = FVector3f(B[3], B[4], B[5]);
	const uint32 Data = MakeTag("DATA");
	R.Read(Data, 0, Out.Density);
	R.Read(Data, 1, Out.MinSlope);
	R.Read(Data, 2, Out.MaxSlope);
	R.Read(Data, 4, Out.UnitsFromWater);
	R.Read(Data, 8, Out.WaterRule);
	R.Read(Data, 12, Out.PositionRange);
	R.Read(Data, 16, Out.HeightRange);
	R.Read(Data, 20, Out.ColorRange);
	R.Read(Data, 24, Out.WavePeriod);
	R.Read(Data, 28, Out.Flags);
	return true;
}

TArray<FFormKey> CEData::ReadLandTextureGrasses(const FFormDatabase& Database, const FFormKey& LandTexture)
{
	TArray<FFormKey> Out;
	FRecordData Ltex;
	FString Error;
	if (LandTexture.IsNull() || !Database.Read(LandTexture, Ltex, Error) || Ltex.Type != MakeTag("LTEX")) return Out;
	for (int32 i = 0; i < Ltex.Count(MakeTag("GNAM")); ++i)
	{
		uint32 Id = 0;
		if (Ltex.Read(MakeTag("GNAM"), 0, Id, i) && Id) Out.Add(Ltex.ResolveFormId(Id));
	}
	return Out;
}
