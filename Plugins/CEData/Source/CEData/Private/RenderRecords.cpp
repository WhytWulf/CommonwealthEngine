// SPDX-License-Identifier: MIT
#include "CEData/RenderRecords.h"
#include "CEData/DataPath.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

#include "Misc/Paths.h"

using CEData::MakeTag;

namespace
{
	/** A model path must be printable text; some record types reuse MODL for other data. */
	bool IsPlausiblePath(const FString& S)
	{
		if (S.IsEmpty())
		{
			return false;
		}
		for (const TCHAR Ch : S)
		{
			if (Ch < 32 || Ch > 126)
			{
				return false;
			}
		}
		return true;
	}

	FColor ReadColor(const FRecordData& R, uint32 Tag, int32 Offset)
	{
		uint8 C[4] = { 0, 0, 0, 0 };
		R.Read(Tag, Offset, C);
		return FColor(C[0], C[1], C[2], 255);
	}

	bool ReadPlacement(TConstArrayView<uint8> Bytes, int32 Offset, FPlacement& Out, bool bWithScale)
	{
		const int32 Need = bWithScale ? 28 : 24;
		if (Offset + Need > Bytes.Num())
		{
			return false;
		}
		float F[7] = { 0, 0, 0, 0, 0, 0, 1 };
		FMemory::Memcpy(F, Bytes.GetData() + Offset, Need);
		Out.Position = FVector3f(F[0], F[1], F[2]);
		Out.Rotation = FVector3f(F[3], F[4], F[5]);
		Out.Scale = bWithScale ? F[6] : 1.f;
		return true;
	}
}

FString CEData::MeshDataPath(const FString& Model)
{
	const FString Normalized = NormalizeDataPath(Model);
	return Normalized.StartsWith(TEXT("meshes/")) ? Normalized : TEXT("meshes/") + Normalized;
}

bool CEData::IsMarker(const FBaseObject& Base)
{
	static const FName Fallout4(TEXT("Fallout4.esm"));
	if (Base.Form.Plugin == Fallout4 && Base.Form.LocalId < 0x800)
	{
		return true;
	}
	return !Base.Model.IsEmpty() && MeshDataPath(Base.Model).StartsWith(TEXT("meshes/marker"));
}

bool CEData::DecodeCell(const FRecordData& R, FCellInfo& Out)
{
	if (R.Type != MakeTag("CELL"))
	{
		return false;
	}
	Out = FCellInfo();
	Out.Form = R.Form;
	Out.EditorId = R.GetString(MakeTag("EDID"));

	uint16 Flags = 0;
	if (R.Read(MakeTag("DATA"), 0, Flags))
	{
		Out.bInterior = (Flags & 0x1) != 0;
	}

	// XCLL: the first 40 bytes and the fog-far / fade block are well documented.
	constexpr uint32 XCLL = MakeTag("XCLL");
	if (R.Get(XCLL).Num() >= 40)
	{
		FCellLighting& L = Out.Lighting;
		Out.bHasLighting = true;
		L.Ambient = ReadColor(R, XCLL, 0);
		L.Directional = ReadColor(R, XCLL, 4);
		L.FogNearColor = ReadColor(R, XCLL, 8);
		R.Read(XCLL, 12, L.FogNear);
		R.Read(XCLL, 16, L.FogFar);
		R.Read(XCLL, 20, L.DirectionalRotationXY);
		R.Read(XCLL, 24, L.DirectionalRotationZ);
		R.Read(XCLL, 28, L.DirectionalFade);
		R.Read(XCLL, 36, L.FogPower);
		if (R.Get(XCLL).Num() >= 88)
		{
			L.FogFarColor = ReadColor(R, XCLL, 72);
			R.Read(XCLL, 76, L.FogMax);
			R.Read(XCLL, 80, L.LightFadeBegin);
			R.Read(XCLL, 84, L.LightFadeEnd);
		}
	}
	Out.LightingTemplate = R.GetFormKey(MakeTag("LTMP"));
	return true;
}

bool CEData::DecodeReference(const FRecordData& R, FPlacedReference& Out)
{
	Out = FPlacedReference();
	Out.Form = R.Form;
	Out.Type = R.Type;
	Out.bDeleted = R.IsDeleted();
	Out.bInitiallyDisabled = R.IsInitiallyDisabled();
	Out.Base = R.GetFormKey(MakeTag("NAME"));
	ReadPlacement(R.Get(MakeTag("DATA")), 0, Out.Placement, false);
	R.Read(MakeTag("XSCL"), 0, Out.Placement.Scale);
	R.Read(MakeTag("XRDS"), 0, Out.RadiusOverride);
	// Deleted references may have no data at all; that's still a valid decode.
	return Out.bDeleted || !Out.Base.IsNull();
}

bool CEData::DecodeBaseObject(const FRecordData& R, FBaseObject& Out)
{
	Out = FBaseObject();
	Out.Form = R.Form;
	Out.Type = R.Type;
	Out.EditorId = R.GetString(MakeTag("EDID"));
	if (R.Type == MakeTag("ARMO"))
	{
		// Armour: MODL holds armature form IDs; the world (ground) model is MOD2, or MOD4 (female).
		Out.Model = R.GetString(MakeTag("MOD2"));
		if (!IsPlausiblePath(Out.Model))
		{
			Out.Model = R.GetString(MakeTag("MOD4"));
		}
	}
	else if (R.Type != MakeTag("ARMA"))
	{
		Out.Model = R.GetString(MakeTag("MODL"));
	}
	if (!IsPlausiblePath(Out.Model))
	{
		Out.Model.Reset();
	}

	if (R.Type == MakeTag("LIGH"))
	{
		constexpr uint32 DATA = MakeTag("DATA");
		Out.bIsLight = true;
		R.Read(DATA, 4, Out.Light.Radius);
		Out.Light.Color = ReadColor(R, DATA, 8);
		R.Read(DATA, 12, Out.Light.Flags);
		R.Read(DATA, 16, Out.Light.FalloffExponent);
		R.Read(DATA, 20, Out.Light.FieldOfView);
		R.Read(DATA, 24, Out.Light.NearClip);
		R.Read(MakeTag("FNAM"), 0, Out.Light.Fade);
	}
	else if (R.Type == MakeTag("SCOL"))
	{
		// Parts: ONAM (base object) followed by DATA (array of 28-byte placements).
		int32 OnamIndex = 0, DataIndex = 0;
		for (const FRecordData::FField& Field : R.Fields)
		{
			if (Field.Tag == MakeTag("ONAM"))
			{
				FStaticCollectionPart& Part = Out.Parts.AddDefaulted_GetRef();
				uint32 Raw = 0;
				R.Read(MakeTag("ONAM"), 0, Raw, OnamIndex++);
				Part.Base = R.ResolveFormId(Raw);
			}
			else if (Field.Tag == MakeTag("DATA") && Out.Parts.Num() > 0)
			{
				const TConstArrayView<uint8> Bytes = R.Get(MakeTag("DATA"), DataIndex++);
				for (int32 At = 0; At + 28 <= Bytes.Num(); At += 28)
				{
					ReadPlacement(Bytes, At, Out.Parts.Last().Placements.AddDefaulted_GetRef(), true);
				}
			}
		}
	}
	return true;
}

bool CEData::BuildCellRenderList(const FFormDatabase& Database, const FFormKey& Cell, FCellRenderList& Out, FString& OutError,
	TFunction<bool(const FString& MeshPath)> MeshExists)
{
	Out = FCellRenderList();
	FRecordData Record;
	if (!Database.Read(Cell, Record, OutError) || !DecodeCell(Record, Out.Cell))
	{
		if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("%s is not a cell"), *Cell.ToString());
		return false;
	}

	TMap<FFormKey, TSharedPtr<FBaseObject>> BaseCache;
	auto GetBase = [&](const FFormKey& Key) -> TSharedPtr<FBaseObject>
	{
		if (const TSharedPtr<FBaseObject>* Cached = BaseCache.Find(Key))
		{
			return *Cached;
		}
		TSharedPtr<FBaseObject> Base;
		FRecordData BaseRecord;
		FString Error;
		if (Database.Read(Key, BaseRecord, Error))
		{
			Base = MakeShared<FBaseObject>();
			DecodeBaseObject(BaseRecord, *Base);
		}
		BaseCache.Add(Key, Base);
		return Base;
	};

	for (const FFormKey& RefKey : Database.GetCellReferences(Cell))
	{
		++Out.NumReferences;
		FRecordData RefRecord;
		FString Error;
		FPlacedReference Ref;
		if (!Database.Read(RefKey, RefRecord, Error) || !DecodeReference(RefRecord, Ref))
		{
			if (Out.NumDecodeErrors++ < 10)
			{
				Out.Errors.Add(Error.IsEmpty() ? FString::Printf(TEXT("%s: no base object"), *RefKey.ToString()) : Error);
			}
			continue;
		}
		if (Ref.bDeleted) { ++Out.NumDeleted; continue; }
		if (Ref.bInitiallyDisabled) { ++Out.NumInitiallyDisabled; continue; }
		if (Ref.Type == MakeTag("ACHR")) { ++Out.NumActors; continue; }

		const TSharedPtr<FBaseObject> Base = GetBase(Ref.Base);
		if (!Base)
		{
			++Out.NumMissingBase;
			continue;
		}
		if (IsMarker(*Base))
		{
			Out.Markers.Add({ Ref.Form, Base->Form, Base->EditorId, Ref.Placement });
			continue;
		}

		auto MakeItem = [&](const FBaseObject& Object) -> FCellRenderList::FItem&
		{
			FCellRenderList::FItem& Item = Out.Items.AddDefaulted_GetRef();
			Item.Reference = Ref.Form;
			Item.Base = Object.Form;
			Item.BaseType = Object.Type;
			Item.MeshPath = Object.Model.IsEmpty() ? FString() : MeshDataPath(Object.Model);
			Item.Placement = Ref.Placement;
			Item.bIsLight = Object.bIsLight;
			Item.Light = Object.Light;
			if (Object.bIsLight && Ref.RadiusOverride > 0.f)
			{
				Item.Light.Radius = uint32(Ref.RadiusOverride);
			}
			return Item;
		};

		const bool bUseCombined = Base->Parts.Num() > 0 && !Base->Model.IsEmpty()
			&& (!MeshExists || MeshExists(MeshDataPath(Base->Model)));
		if (bUseCombined)
		{
			++Out.NumCollectionsCombined;
			MakeItem(*Base);
		}
		else if (Base->Parts.Num() > 0)
		{
			++Out.NumCollectionsExpanded;
			for (const FStaticCollectionPart& Part : Base->Parts)
			{
				const TSharedPtr<FBaseObject> PartBase = GetBase(Part.Base);
				if (!PartBase || PartBase->Model.IsEmpty())
				{
					++(PartBase ? Out.NumNoMesh : Out.NumMissingBase);
					continue;
				}
				for (const FPlacement& Local : Part.Placements)
				{
					FCellRenderList::FItem& Item = MakeItem(*PartBase);
					Item.bHasLocal = true;
					Item.Local = Local;
				}
			}
		}
		else if (!Base->Model.IsEmpty() || Base->bIsLight)
		{
			MakeItem(*Base);
		}
		else
		{
			++Out.NumNoMesh;
		}
	}
	return true;
}

TArray<FString> CEData::GetArchiveLoadList(TConstArrayView<FString> IniContents, const FLoadOrder& LoadOrder,
	TFunctionRef<bool(const FString&)> Exists)
{
	// Later ini files override earlier ones per key.
	static const TCHAR* Keys[] = {
		TEXT("sResourceStartUpArchiveList"),
		TEXT("sResourceIndexFileList"),
		TEXT("SResourceArchiveList"),
		TEXT("SResourceArchiveList2"),
	};
	TMap<FString, FString> Values;
	for (const FString& Content : IniContents)
	{
		TArray<FString> Lines;
		Content.ParseIntoArrayLines(Lines);
		bool bInArchive = false;
		for (FString Line : Lines)
		{
			Line.TrimStartAndEndInline();
			if (Line.StartsWith(TEXT("[")))
			{
				bInArchive = Line.Equals(TEXT("[Archive]"), ESearchCase::IgnoreCase);
				continue;
			}
			FString Key, Value;
			if (bInArchive && Line.Split(TEXT("="), &Key, &Value))
			{
				Values.Add(Key.TrimEnd().ToLower(), Value.TrimStart());
			}
		}
	}

	TArray<FString> Result;
	TSet<FString> Seen;
	auto Add = [&](const FString& Name)
	{
		const FString Trimmed = Name.TrimStartAndEnd();
		if (!Trimmed.IsEmpty() && !Seen.Contains(Trimmed.ToLower()) && Exists(Trimmed))
		{
			Seen.Add(Trimmed.ToLower());
			Result.Add(Trimmed);
		}
	};

	for (const TCHAR* Key : Keys)
	{
		if (const FString* List = Values.Find(FString(Key).ToLower()))
		{
			TArray<FString> Names;
			List->ParseIntoArray(Names, TEXT(","));
			for (const FString& Name : Names)
			{
				Add(Name);
			}
		}
	}
	for (const FLoadOrder::FEntry& Entry : LoadOrder.GetEntries())
	{
		const FString Base = FPaths::GetBaseFilename(Entry.Header.FileName);
		Add(Base + TEXT(" - Main.ba2"));
		Add(Base + TEXT(" - Textures.ba2"));
	}
	return Result;
}
