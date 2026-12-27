// SPDX-License-Identifier: MIT
#include "CEData/RenderRecords.h"
#include "CEData/DataPath.h"
#include "CEData/NifFile.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

#include "Misc/Paths.h"
#include "HAL/IConsoleManager.h"

static TAutoConsoleVariable<bool> CVarDumpReferences(TEXT("ce.DumpReferences"), false,
	TEXT("Logs every placed reference of each cell built: winning plugin, base, placement and flags (diagnostics)."));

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

	/** Values XCLL and LGTM DATA share: offsets 0-40 and 72-88. */
	void ReadLightingBlock(const FRecordData& R, uint32 Tag, FCellLighting& L)
	{
		L.Ambient = ReadColor(R, Tag, 0);
		L.Directional = ReadColor(R, Tag, 4);
		L.FogNearColor = ReadColor(R, Tag, 8);
		R.Read(Tag, 12, L.FogNear);
		R.Read(Tag, 16, L.FogFar);
		R.Read(Tag, 20, L.DirectionalRotationXY);
		R.Read(Tag, 24, L.DirectionalRotationZ);
		R.Read(Tag, 28, L.DirectionalFade);
		R.Read(Tag, 32, L.ClipDistance);
		R.Read(Tag, 36, L.FogPower);
		if (R.Get(Tag).Num() >= 88)
		{
			L.FogFarColor = ReadColor(R, Tag, 72);
			R.Read(Tag, 76, L.FogMax);
			R.Read(Tag, 80, L.LightFadeBegin);
			R.Read(Tag, 84, L.LightFadeEnd);
		}
	}

	/** Six face colours (X+, X-, Y+, Y-, Z+, Z-), specular colour and fresnel power: 32 bytes. */
	void ReadDirectionalAmbient(const FRecordData& R, uint32 Tag, int32 Offset, FCellLighting& L)
	{
		if (R.Get(Tag).Num() < Offset + 32)
		{
			return;
		}
		L.bHasDirectionalAmbient = true;
		for (int32 i = 0; i < FCellLighting::NumFaces; ++i)
		{
			L.DirectionalAmbient[i] = ReadColor(R, Tag, Offset + 4 * i);
		}
		L.Specular = ReadColor(R, Tag, Offset + 24);
		R.Read(Tag, Offset + 28, L.FresnelPower);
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
	if (Base.Type == MakeTag("IDLM")) return true; // idle markers: where actors play idles, never drawn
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

	constexpr uint32 XCLL = MakeTag("XCLL");
	if (R.Get(XCLL).Num() >= 40)
	{
		Out.bHasLighting = true;
		ReadLightingBlock(R, XCLL, Out.Lighting);
		// Directional ambient sits inline in XCLL (LGTM keeps it in DALC).
		ReadDirectionalAmbient(R, XCLL, 40, Out.Lighting);
		R.Read(XCLL, 88, Out.Lighting.InheritFlags);
	}
	Out.LightingTemplate = R.GetFormKey(MakeTag("LTMP"));
	Out.ImageSpace = R.GetFormKey(MakeTag("XCIM"));
	Out.MusicType = R.GetFormKey(MakeTag("XCMO"));
	Out.AcousticSpace = R.GetFormKey(MakeTag("XCAS"));
	for (int32 Offset = 0; Offset + 4 <= R.Get(MakeTag("XCLR")).Num(); Offset += 4) Out.Regions.Add(R.GetFormKey(MakeTag("XCLR"), Offset));
	if (!Out.bInterior && (Flags & 0x2))
	{
		Out.bHasWater = true;
		float Height = 0.f;
		// XCLW of FLT_MAX means the worldspace's default height (xEdit shows it as "Default"); the harbour and
		// river cells all use it.
		if (R.Read(MakeTag("XCLW"), 0, Height) && Height < 1e30f)
		{
			Out.bHasWaterHeight = true;
			Out.WaterHeight = Height;
		}
		Out.WaterType = R.GetFormKey(MakeTag("XCWT"));
	}
	return true;
}

bool CEData::DecodeWaterType(const FRecordData& R, FWaterType& Out)
{
	Out = FWaterType();
	if (R.Type != MakeTag("WATR"))
	{
		return false;
	}
	Out.EditorId = R.GetString(MakeTag("EDID"));
	auto Color = [&](int32 Offset, FColor& C)
	{
		uint8 Rgb[3];
		if (R.Read(MakeTag("DNAM"), Offset, Rgb[0]) && R.Read(MakeTag("DNAM"), Offset + 1, Rgb[1]) && R.Read(MakeTag("DNAM"), Offset + 2, Rgb[2]))
		{
			C = FColor(Rgb[0], Rgb[1], Rgb[2]);
		}
	};
	// DNAM (xEdit): fog depth, shallow and deep colour (RGBA bytes), colour ranges, shallow and deep alpha, alpha
	// ranges, underwater colour, fog amount, near, far; physical properties; reflection colour at 96.
	constexpr uint32 DNAM = MakeTag("DNAM");
	R.Read(DNAM, 0, Out.FogDepth);
	Color(4, Out.ShallowColor);
	Color(8, Out.DeepColor);
	R.Read(DNAM, 20, Out.ShallowAlpha);
	R.Read(DNAM, 24, Out.DeepAlpha);
	Color(36, Out.UnderwaterColor);
	R.Read(DNAM, 40, Out.UnderwaterFogAmount);
	R.Read(DNAM, 44, Out.UnderwaterFogNear);
	R.Read(DNAM, 48, Out.UnderwaterFogFar);
	Color(96, Out.ReflectionColor);
	const uint32 Noise[3] = { MakeTag("NAM2"), MakeTag("NAM3"), MakeTag("NAM4") };
	for (int32 i = 0; i < 3; ++i)
	{
		FString Path = R.GetString(Noise[i]);
		if (!Path.IsEmpty())
		{
			Out.NoiseTextures[i] = NormalizeDataPath(Path); // stored as "data\\textures\\..."
		}
	}
	R.Read(MakeTag("NAM0"), 0, Out.Scroll.X);
	R.Read(MakeTag("NAM0"), 4, Out.Scroll.Y);
	Out.ConsumeSpell = R.GetFormKey(MakeTag("XNAM"));
	Out.ContactSpell = R.GetFormKey(MakeTag("YNAM"));
	return true;
}

bool CEData::DecodeLightingTemplate(const FRecordData& R, FCellLighting& Out)
{
	Out = FCellLighting();
	if (R.Type != MakeTag("LGTM") || R.Get(MakeTag("DATA")).Num() < 40)
	{
		return false;
	}
	ReadLightingBlock(R, MakeTag("DATA"), Out);
	ReadDirectionalAmbient(R, MakeTag("DALC"), 0, Out);
	return true;
}

bool CEData::DecodeImageSpace(const FRecordData& R, FImageSpace& Out)
{
	Out = FImageSpace();
	if (R.Type != MakeTag("IMGS"))
	{
		return false;
	}
	Out.Form = R.Form;
	Out.EditorId = R.GetString(MakeTag("EDID"));
	// HNAM: eye adapt speed, (tonemapping), bloom threshold, bloom scale, exposure max, exposure min, sunlight scale, sky scale, middle grey.
	constexpr uint32 HNAM = MakeTag("HNAM");
	if (R.Get(HNAM).Num() >= 36)
	{
		R.Read(HNAM, 0, Out.EyeAdaptSpeed);
		R.Read(HNAM, 8, Out.BloomThreshold);
		R.Read(HNAM, 12, Out.BloomScale);
		R.Read(HNAM, 16, Out.ExposureMax);
		R.Read(HNAM, 20, Out.ExposureMin);
		R.Read(HNAM, 24, Out.SunlightScale);
		R.Read(HNAM, 28, Out.SkyScale);
		R.Read(HNAM, 32, Out.MiddleGray);
	}
	// CNAM: saturation, brightness, contrast. TNAM: tint amount, then RGB as floats.
	R.Read(MakeTag("CNAM"), 0, Out.Saturation);
	R.Read(MakeTag("CNAM"), 4, Out.Brightness);
	R.Read(MakeTag("CNAM"), 8, Out.Contrast);
	constexpr uint32 TNAM = MakeTag("TNAM");
	if (R.Get(TNAM).Num() >= 16)
	{
		R.Read(TNAM, 0, Out.TintAmount);
		R.Read(TNAM, 4, Out.Tint.R);
		R.Read(TNAM, 8, Out.Tint.G);
		R.Read(TNAM, 12, Out.Tint.B);
	}
	return true;
}

FCellLighting CEData::ResolveLighting(const FCellLighting& Cell, const FCellLighting& Template)
{
	using L = FCellLighting;
	FCellLighting Out = Cell;
	const uint32 F = Cell.InheritFlags;
	if (F & L::InheritAmbient)
	{
		Out.Ambient = Template.Ambient;
		for (int32 i = 0; i < L::NumFaces; ++i) Out.DirectionalAmbient[i] = Template.DirectionalAmbient[i];
		Out.bHasDirectionalAmbient = Template.bHasDirectionalAmbient;
		Out.Specular = Template.Specular;
		Out.FresnelPower = Template.FresnelPower;
	}
	if (F & L::InheritDirectional) Out.Directional = Template.Directional;
	if (F & L::InheritFogColor) { Out.FogNearColor = Template.FogNearColor; Out.FogFarColor = Template.FogFarColor; }
	if (F & L::InheritFogNear) Out.FogNear = Template.FogNear;
	if (F & L::InheritFogFar) Out.FogFar = Template.FogFar;
	if (F & L::InheritDirectionalRotation) { Out.DirectionalRotationXY = Template.DirectionalRotationXY; Out.DirectionalRotationZ = Template.DirectionalRotationZ; }
	if (F & L::InheritDirectionalFade) Out.DirectionalFade = Template.DirectionalFade;
	if (F & L::InheritClipDistance) Out.ClipDistance = Template.ClipDistance;
	if (F & L::InheritFogPower) Out.FogPower = Template.FogPower;
	if (F & L::InheritFogMax) Out.FogMax = Template.FogMax;
	if (F & L::InheritLightFadeDistances) { Out.LightFadeBegin = Template.LightFadeBegin; Out.LightFadeEnd = Template.LightFadeEnd; }
	return Out;
}

namespace
{
	FRWLock StartDisabledLock;
	TSet<FFormKey> StartDisabled;
	std::atomic<bool> bWorldStartActive{ true };
}

void CEData::EndWorldStart()
{
	bWorldStartActive = false;
	FWriteScopeLock Lock(StartDisabledLock);
	StartDisabled.Reset();
}

bool CEData::IsWorldStartActive()
{
	return bWorldStartActive;
}

void CEData::SetStartDisabled(const TArray<FFormKey>& References)
{
	FWriteScopeLock Lock(StartDisabledLock);
	StartDisabled = TSet<FFormKey>(References);
}

bool CEData::IsStartDisabled(const FFormKey& Reference)
{
	FReadScopeLock Lock(StartDisabledLock);
	return StartDisabled.Contains(Reference);
}

FFormKey CEData::ParseFormKey(const FString& Text)
{
	FString Plugin, Id;
	if (!Text.TrimStartAndEnd().Split(TEXT(":"), &Plugin, &Id, ESearchCase::IgnoreCase, ESearchDir::FromEnd) || Plugin.IsEmpty() || Id.IsEmpty()) return FFormKey();
	return FFormKey(FName(*Plugin), uint32(FCString::Strtoui64(*Id, nullptr, 16)));
}

bool CEData::IsReferenceInitiallyEnabled(const FFormDatabase& Database, const FFormKey& Reference, TMap<FFormKey, bool>* Cache)
{
	static const FFormKey Player(FName(TEXT("Fallout4.esm")), 0x14);
	TMap<FFormKey, bool> LocalCache;
	TMap<FFormKey, bool>& Known = Cache ? *Cache : LocalCache;
	// Walk up the chain, then resolve back down. Loops (bad data) count as enabled.
	TArray<TPair<FFormKey, bool>> Chain; // reference, opposite-to-its-parent
	FFormKey At = Reference;
	bool bResult = true;
	for (int32 Depth = 0; ; ++Depth)
	{
		if (At == Player) { bResult = true; break; }
		if (IsStartDisabled(At)) { Known.Add(At, false); bResult = false; break; }
		if (const bool* Found = Known.Find(At)) { bResult = *Found; break; }
		FRecordData Record;
		FString Error;
		FPlacedReference Ref;
		if (Depth > 32 || !Database.Read(At, Record, Error) || !DecodeReference(Record, Ref))
		{
			bResult = true; // unknown parents don't hide anything
			break;
		}
		// With an enable parent, the reference's own "initially disabled" is ignored (as the Creation Kit says): the
		// parent decides (Vault 111's lift trigger is flagged disabled and follows its enable marker).
		if (Ref.bDeleted || (Ref.bInitiallyDisabled && Ref.EnableParent.IsNull()))
		{
			Known.Add(At, false);
			bResult = false;
			break;
		}
		if (Ref.EnableParent.IsNull())
		{
			Known.Add(At, true);
			bResult = true;
			break;
		}
		Chain.Add({ At, Ref.bEnableParentOpposite });
		At = Ref.EnableParent;
	}
	for (int32 i = Chain.Num() - 1; i >= 0; --i)
	{
		bResult = Chain[i].Value ? !bResult : bResult;
		Known.Add(Chain[i].Key, bResult);
	}
	return bResult;
}

bool CEData::DecodeReference(const FRecordData& R, FPlacedReference& Out)
{
	Out = FPlacedReference();
	Out.Form = R.Form;
	Out.Type = R.Type;
	Out.bDeleted = R.IsDeleted();
	Out.bInitiallyDisabled = R.IsInitiallyDisabled();
	Out.bStartsDead = R.Type == MakeTag("ACHR") && (R.Flags & 0x200) != 0;
	Out.Base = R.GetFormKey(MakeTag("NAME"));
	// XESP: parent, flags (bit 0 = opposite state).
	Out.EnableParent = R.GetFormKey(MakeTag("XESP"), 0);
	uint32 EnableFlags = 0;
	R.Read(MakeTag("XESP"), 4, EnableFlags);
	Out.bEnableParentOpposite = (EnableFlags & 1) != 0;
	ReadPlacement(R.Get(MakeTag("DATA")), 0, Out.Placement, false);
	R.Read(MakeTag("XSCL"), 0, Out.Placement.Scale);
	R.Read(MakeTag("XCNT"), 0, Out.Count);
	Out.MaterialSwap = R.GetFormKey(MakeTag("XMSP"));
	Out.Count = FMath::Max(Out.Count, 1);
	R.Read(MakeTag("XRDS"), 0, Out.RadiusOffset);
	// XLIG: FOV offset, fade offset, end distance cap, shadow depth bias, near clip, volumetric intensity.
	R.Read(MakeTag("XLIG"), 0, Out.LightFovOffset);
	R.Read(MakeTag("XLIG"), 4, Out.LightFadeOffset);
	// XPRM: half-extents (3 floats), colour (3 floats), unknown float, shape type.
	R.Read(MakeTag("XPRM"), 0, Out.PrimitiveExtents.X);
	R.Read(MakeTag("XPRM"), 4, Out.PrimitiveExtents.Y);
	R.Read(MakeTag("XPRM"), 8, Out.PrimitiveExtents.Z);
	R.Read(MakeTag("XPRM"), 28, Out.PrimitiveType);
	Out.PortalOrigin = R.GetFormKey(MakeTag("XPOD"), 0);
	Out.PortalDestination = R.GetFormKey(MakeTag("XPOD"), 4);
	for (int32 i = 0; ; ++i)
	{
		const TConstArrayView<uint8> Linked = R.Get(MakeTag("XLRM"), i);
		if (Linked.Num() < 4)
		{
			break;
		}
		for (int32 At = 0; At + 4 <= Linked.Num(); At += 4)
		{
			uint32 Raw = 0;
			FMemory::Memcpy(&Raw, Linked.GetData() + At, 4);
			Out.LinkedRooms.Add(R.ResolveFormId(Raw));
		}
	}
	// XAPR: (parent form ID, delay) pairs.
	{
		const TConstArrayView<uint8> Parents = R.Get(MakeTag("XAPR"));
		for (int32 At = 0; At + 8 <= Parents.Num(); At += 8)
		{
			uint32 Raw = 0;
			FMemory::Memcpy(&Raw, Parents.GetData() + At, 4);
			const FFormKey Parent = R.ResolveFormId(Raw);
			if (!Parent.IsNull()) Out.ActivateParents.Add(Parent);
		}
	}
	Out.bOpenByDefault = R.Has(MakeTag("ONAM"));
	// XBSD: slack, thickness, half extents (3 floats), detached end (byte).
	if (R.Has(MakeTag("XBSD")))
	{
		Out.bHasSpline = true;
		R.Read(MakeTag("XBSD"), 0, Out.SplineSlack);
		R.Read(MakeTag("XBSD"), 4, Out.SplineThickness);
		R.Read(MakeTag("XBSD"), 8, Out.SplineHalfExtents.X);
		R.Read(MakeTag("XBSD"), 12, Out.SplineHalfExtents.Y);
		R.Read(MakeTag("XBSD"), 16, Out.SplineHalfExtents.Z);
		uint8 Detached = 0;
		R.Read(MakeTag("XBSD"), 20, Detached);
		Out.bSplineDetachedEnd = Detached != 0;
	}
	// XTEL: destination door, position (3 floats), rotation (3 floats, radians), flags.
	const TConstArrayView<uint8> Teleport = R.Get(MakeTag("XTEL"));
	if (Teleport.Num() >= 28)
	{
		Out.TeleportDoor = R.GetFormKey(MakeTag("XTEL"), 0);
		Out.bHasTeleport = !Out.TeleportDoor.IsNull() && ReadPlacement(Teleport, 4, Out.TeleportPlacement, false);
	}
	// XRGD: 28 bytes per body: bone id byte, 3 unknown bytes, position, rotation.
	const TConstArrayView<uint8> Ragdoll = R.Get(MakeTag("XRGD"));
	for (int32 At = 0; At + 28 <= Ragdoll.Num() && Out.RagdollPose.Num() < 256; At += 28)
	{
		FPlacement Bone;
		if (!ReadPlacement(Ragdoll, At + 4, Bone, false)) break;
		Out.RagdollPose.Add(Bone);
		Out.RagdollBones.Add(Ragdoll[At]);
	}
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
		Out.ModelSwap = R.GetFormKey(MakeTag("MODS"));
	}
	if (!IsPlausiblePath(Out.Model))
	{
		Out.Model.Reset();
	}

	if (R.Type == MakeTag("ACTI"))
	{
		Out.WaterType = R.GetFormKey(MakeTag("WNAM"));
		Out.ActivateSound = R.GetFormKey(MakeTag("VNAM"));
		Out.bIsRadio = DecodeRadioReceiver(R, Out.Radio);
	}
	if (R.Type == MakeTag("ACTI") || R.Type == MakeTag("MSTT") || R.Type == MakeTag("TACT"))
	{
		Out.LoopingSound = R.GetFormKey(MakeTag("SNAM"));
	}
	if (R.Type == MakeTag("DOOR"))
	{
		R.Read(MakeTag("FNAM"), 0, Out.DoorFlags);
		Out.OpenSound = R.GetFormKey(MakeTag("SNAM"));
		Out.CloseSound = R.GetFormKey(MakeTag("ANAM"));
		Out.LoopingSound = R.GetFormKey(MakeTag("BNAM"));
	}
	if (R.Type == MakeTag("CONT"))
	{
		Out.OpenSound = R.GetFormKey(MakeTag("SNAM"));
		Out.CloseSound = R.GetFormKey(MakeTag("QNAM"));
	}
	if (R.Type == MakeTag("SOUN"))
	{
		Out.LoopingSound = R.GetFormKey(MakeTag("SDSC"));
		const TConstArrayView<uint8> Repeat = R.Get(MakeTag("REPT"));
		if (Repeat.Num() >= 8)
		{
			Out.bSoundRepeats = true;
			FMemory::Memcpy(&Out.SoundRepeatMin, Repeat.GetData(), 4);
			FMemory::Memcpy(&Out.SoundRepeatMax, Repeat.GetData() + 4, 4);
		}
	}
	if (R.Type == MakeTag("BNDS"))
	{
		// DNAM: tiles (float), slices (u16), tiles relative to length (u16), colour (3 floats), wind sensibility, wind flexibility.
		constexpr uint32 DNAM = MakeTag("DNAM");
		Out.bIsSpline = true;
		uint16 Slices = 4, PerLength = 0;
		R.Read(DNAM, 0, Out.Spline.Tiles);
		R.Read(DNAM, 4, Slices);
		R.Read(DNAM, 6, PerLength);
		R.Read(DNAM, 8, Out.Spline.Color.R);
		R.Read(DNAM, 12, Out.Spline.Color.G);
		R.Read(DNAM, 16, Out.Spline.Color.B);
		R.Read(DNAM, 20, Out.Spline.WindSensibility);
		R.Read(DNAM, 24, Out.Spline.WindFlexibility);
		Out.Spline.Slices = FMath::Clamp(int32(Slices), 3, 16);
		Out.Spline.bTilesPerLength = PerLength != 0;
		Out.Spline.TextureSet = R.GetFormKey(MakeTag("TNAM"));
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
		if (const FString Gobo = R.GetString(MakeTag("NAM0")); !Gobo.IsEmpty()) Out.Light.Gobo = TextureDataPath(Gobo);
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
	TFunction<bool(const FString& MeshPath)> MeshExists, TConstArrayView<FFormKey> ExtraReferences)
{
	Out = FCellRenderList();
	FRecordData Record;
	if (!Database.Read(Cell, Record, OutError) || !DecodeCell(Record, Out.Cell))
	{
		if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("%s is not a cell"), *Cell.ToString());
		return false;
	}

	// Lighting: a cell without XCLL takes everything from its template.
	Out.Lighting = Out.Cell.Lighting;
	if (!Out.Cell.bHasLighting)
	{
		Out.Lighting.InheritFlags = FCellLighting::InheritAll;
	}
	if (!Out.Cell.LightingTemplate.IsNull())
	{
		FRecordData TemplateRecord;
		FCellLighting Template;
		FString Error;
		if (Database.Read(Out.Cell.LightingTemplate, TemplateRecord, Error) && DecodeLightingTemplate(TemplateRecord, Template))
		{
			Out.Lighting = ResolveLighting(Out.Lighting, Template);
		}
		else
		{
			Out.Errors.Add(FString::Printf(TEXT("lighting template %s: %s"), *Out.Cell.LightingTemplate.ToString(), Error.IsEmpty() ? TEXT("not an LGTM record") : *Error));
		}
	}
	if (!Out.Cell.ImageSpace.IsNull())
	{
		FRecordData ImageSpaceRecord;
		FString Error;
		Out.bHasImageSpace = Database.Read(Out.Cell.ImageSpace, ImageSpaceRecord, Error) && DecodeImageSpace(ImageSpaceRecord, Out.ImageSpace);
		if (!Out.bHasImageSpace)
		{
			Out.Errors.Add(FString::Printf(TEXT("image space %s: %s"), *Out.Cell.ImageSpace.ToString(), Error.IsEmpty() ? TEXT("not an IMGS record") : *Error));
		}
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

	// RoomMarker and PortalMarker (Fallout4.esm engine objects).
	static const FName Fallout4(TEXT("Fallout4.esm"));
	constexpr uint32 RoomMarkerId = 0x1F;
	constexpr uint32 PortalMarkerId = 0x20;
	TArray<FCellRenderList::FPortal> PendingPortals;
	TArray<TPair<FFormKey, FFormKey>> PortalRooms;
	TArray<TArray<FFormKey>> RoomLinks;

	TMap<FFormKey, bool> EnableCache;
	TArray<FFormKey> References(Database.GetCellReferences(Cell));
	References.Append(ExtraReferences.GetData(), ExtraReferences.Num());
	for (const FFormKey& RefKey : References)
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
		if (CVarDumpReferences.GetValueOnAnyThread())
		{
			const FFormDatabase::FLocation* Where = Database.Find(RefKey);
			const TSharedPtr<FBaseObject> DumpBase = Ref.Base.IsNull() ? nullptr : GetBase(Ref.Base);
			const FPlacement& P = Ref.Placement;
			FString TypeName = TEXT("????");
			if (DumpBase)
			{
				for (int32 c = 0; c < 4; ++c) TypeName[c] = TCHAR((DumpBase->Type >> (8 * c)) & 0xFF);
			}
			UE_LOG(LogCEData, Log, TEXT("REF %s [%s] base %s %s '%s' pos (%.1f %.1f %.1f) rot (%.3f %.3f %.3f) scale %.2f%s%s parent %s%s model %s"),
				*RefKey.ToString(), Where ? *Database.GetPluginName(Where->Plugin).ToString() : TEXT("?"), *Ref.Base.ToString(),
				*TypeName,
				DumpBase ? *DumpBase->EditorId : TEXT(""), P.Position.X, P.Position.Y, P.Position.Z, P.Rotation.X, P.Rotation.Y, P.Rotation.Z, P.Scale,
				Ref.bDeleted ? TEXT(" DELETED") : TEXT(""), Ref.bInitiallyDisabled ? TEXT(" DISABLED") : TEXT(""),
				*RefRecord.GetFormKey(MakeTag("XESP")).ToString(),
				(!Ref.EnableParent.IsNull() && !IsReferenceInitiallyEnabled(Database, RefKey, &EnableCache)) ? TEXT(" HIDDEN-BY-PARENT") : TEXT(""), DumpBase ? *DumpBase->Model : TEXT(""));
		}
		if (Ref.bDeleted) { ++Out.NumDeleted; continue; }
		// Disabled from the start (itself or through its enable parent): not drawn. Doors and collision markers are kept,
		// marked, as scripts enable those mid-game (a lift's hidden load door, the floor of a shaft).
		bool bStartsDisabled = false;
		if (Ref.bInitiallyDisabled && Ref.EnableParent.IsNull()) { ++Out.NumInitiallyDisabled; bStartsDisabled = true; }
		else if ((!Ref.EnableParent.IsNull() || IsStartDisabled(RefKey)) && !IsReferenceInitiallyEnabled(Database, RefKey, &EnableCache))
		{
			++Out.NumDisabledByParent;
			bStartsDisabled = true;
		}
		if (bStartsDisabled && Ref.Type == MakeTag("ACHR"))
		{
			// Actors scripts bring in later (the Kellogg memory's Kellogg and scientists): listed, spawned once enabled.
			Out.Actors.Add({ Ref.Form, Ref.Base, Ref.Placement, true, Ref.bStartsDead, Ref.RagdollPose, Ref.RagdollBones });
			continue;
		}
		if (bStartsDisabled)
		{
			const TSharedPtr<FBaseObject> Dormant = Ref.Type == MakeTag("ACHR") || Ref.Base.IsNull() ? nullptr : GetBase(Ref.Base);
			// A hazard a script switches on later (its state is the script subsystem's IsDisabled).
			if (Dormant && Dormant->Type == MakeTag("HAZD")) Out.Hazards.Add({ Ref.Form, Dormant->Form, Ref.Placement });
			if (Dormant && Dormant->Type == MakeTag("DOOR") && Ref.bHasTeleport)
			{
				FCellRenderList::FDoor& Door = Out.Doors.AddDefaulted_GetRef();
				Door.Reference = Ref.Form;
				Door.MeshPath = Dormant->Model.IsEmpty() ? FString() : MeshDataPath(Dormant->Model);
				Door.Placement = Ref.Placement;
				Door.bHasTeleport = true;
				Door.TeleportDoor = Ref.TeleportDoor;
				Door.TeleportPlacement = Ref.TeleportPlacement;
				Door.bAutomatic = (Dormant->DoorFlags & 0x02) != 0;
				Door.bStartsDisabled = true;
				Door.OpenSound = Dormant->OpenSound;
				Door.CloseSound = Dormant->CloseSound;
			}
			else if (Dormant && IsMarker(*Dormant) && Ref.PrimitiveType != 0)
			{
				Out.Markers.Add({ Ref.Form, Dormant->Form, Dormant->EditorId, Ref.Placement, Dormant->Type, Ref.PrimitiveExtents, Ref.PrimitiveType, true });
			}
			// Something drawn (a lamp, a light, a klaxon, steam): kept, hidden, for scripts to switch on (Vault 111's
			// alarm lights as its door opens). Doors, markers and splines stay out.
			const bool bKeep = Dormant && Dormant->Type != MakeTag("DOOR") && !IsMarker(*Dormant) && !Dormant->bIsSpline
				&& (!Dormant->Model.IsEmpty() || Dormant->bIsLight || Dormant->Parts.Num() > 0);
			if (!bKeep) continue;
		}
		if (Ref.Type == MakeTag("ACHR"))
		{
			++Out.NumActors;
			Out.Actors.Add({ Ref.Form, Ref.Base, Ref.Placement, false, Ref.bStartsDead, Ref.RagdollPose, Ref.RagdollBones });
			continue;
		}

		const TSharedPtr<FBaseObject> Base = GetBase(Ref.Base);
		if (!Base)
		{
			++Out.NumMissingBase;
			continue;
		}
		if (Base->Type == MakeTag("ASPC"))
		{
			// A placed acoustic space: a box (or sphere) inside which its reverb and ambient loop are heard (ruins'
			// fake interiors outdoors).
			if (Ref.PrimitiveType != 0 && Ref.PrimitiveExtents.GetMin() > 0.f) Out.AcousticSpaces.Add({ Ref.Form, Base->Form, Ref.Placement, Ref.PrimitiveExtents, Ref.PrimitiveType });
			continue;
		}
		if (Base->bIsRadio) Out.Radios.Add({ Ref.Form, Base->Form, Ref.Placement, Base->Radio });
		if (Base->Type == MakeTag("HAZD"))
		{
			Out.Hazards.Add({ Ref.Form, Base->Form, Ref.Placement });
			if (Base->Model.IsEmpty()) continue;
		}
		if (Base->Type == MakeTag("DOOR"))
		{
			FCellRenderList::FDoor& Door = Out.Doors.AddDefaulted_GetRef();
			Door.Reference = Ref.Form;
			Door.MeshPath = Base->Model.IsEmpty() ? FString() : MeshDataPath(Base->Model);
			Door.Placement = Ref.Placement;
			Door.bOpenByDefault = Ref.bOpenByDefault;
			Door.bHasTeleport = Ref.bHasTeleport;
			Door.TeleportDoor = Ref.TeleportDoor;
			Door.TeleportPlacement = Ref.TeleportPlacement;
			Door.bAutomatic = (Base->DoorFlags & 0x02) != 0;
			Door.OpenSound = Base->OpenSound;
			Door.CloseSound = Base->CloseSound;
		}
		if (!Base->LoopingSound.IsNull() && Base->Type != MakeTag("DOOR"))
		{
			FCellRenderList::FSound& Sound = Out.Sounds.AddDefaulted_GetRef();
			Sound.Reference = Ref.Form;
			Sound.Descriptor = Base->LoopingSound;
			Sound.Placement = Ref.Placement;
			Sound.bRepeats = Base->bSoundRepeats;
			Sound.RepeatMin = Base->SoundRepeatMin;
			Sound.RepeatMax = Base->SoundRepeatMax;
			if (Base->Type == MakeTag("SOUN")) continue;
		}
		if (Base->bIsSpline)
		{
			if (!Ref.bHasSpline)
			{
				++Out.NumNoMesh;
				continue;
			}
			FCellRenderList::FSpline& Spline = Out.Splines.AddDefaulted_GetRef();
			Spline.Reference = Ref.Form;
			Spline.Base = Base->Form;
			Spline.Slack = Ref.SplineSlack;
			Spline.Thickness = Ref.SplineThickness;
			Spline.Type = Base->Spline;
			// Ends at +/- the half extents, turned with the reference (game rotation convention, as for placed objects).
			const FPlacement& P = Ref.Placement;
			FVector3f H = Ref.SplineHalfExtents;
			if (!P.Rotation.IsNearlyZero())
			{
				// The game's rotation (as CEWorld::GameRotationMatrix): v' = Rx(-x) Ry(-y) Rz(-z) v.
				const double Cx = FMath::Cos(-double(P.Rotation.X)), Sx = FMath::Sin(-double(P.Rotation.X));
				const double Cy = FMath::Cos(-double(P.Rotation.Y)), Sy = FMath::Sin(-double(P.Rotation.Y));
				const double Cz = FMath::Cos(-double(P.Rotation.Z)), Sz = FMath::Sin(-double(P.Rotation.Z));
				FVector3d V(H);
				V = FVector3d(Cz * V.X - Sz * V.Y, Sz * V.X + Cz * V.Y, V.Z);
				V = FVector3d(Cy * V.X + Sy * V.Z, V.Y, -Sy * V.X + Cy * V.Z);
				V = FVector3d(V.X, Cx * V.Y - Sx * V.Z, Sx * V.Y + Cx * V.Z);
				H = FVector3f(V);
			}
			Spline.Start = P.Position - H;
			Spline.End = P.Position + H;
			// Texture set: TX00 diffuse, TX01 normal.
			if (!Base->Spline.TextureSet.IsNull())
			{
				FRecordData Set;
				FString SetError;
				if (Database.Read(Base->Spline.TextureSet, Set, SetError))
				{
					const FString Diffuse = Set.GetString(MakeTag("TX00"));
					const FString Normal = Set.GetString(MakeTag("TX01"));
					Spline.Diffuse = TextureDataPath(Diffuse);
					Spline.Normal = TextureDataPath(Normal);
				}
			}
			continue;
		}
		if (IsMarker(*Base))
		{
			Out.Markers.Add({ Ref.Form, Base->Form, Base->EditorId, Ref.Placement, Base->Type, Ref.PrimitiveExtents, Ref.PrimitiveType });
			if (Base->Form.Plugin == Fallout4 && Base->Form.LocalId == RoomMarkerId && Ref.PrimitiveType == 1)
			{
				Out.Rooms.Add({ Ref.Form, Ref.Placement, Ref.PrimitiveExtents });
				RoomLinks.Add(Ref.LinkedRooms);
			}
			else if (Base->Form.Plugin == Fallout4 && Base->Form.LocalId == PortalMarkerId && !Ref.PortalOrigin.IsNull())
			{
				FCellRenderList::FPortal& Portal = PendingPortals.AddDefaulted_GetRef();
				Portal.Reference = Ref.Form;
				Portal.Placement = Ref.Placement;
				Portal.Extents = Ref.PrimitiveExtents;
				PortalRooms.Add({ Ref.PortalOrigin, Ref.PortalDestination });
			}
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
			Item.RagdollPose = Ref.RagdollPose;
			Item.Count = Ref.Count;
			Item.bIsLight = Object.bIsLight;
			Item.Light = Object.Light;
			Item.WaterType = Object.WaterType;
			Item.bStartsDisabled = bStartsDisabled;
			if (!Object.ModelSwap.IsNull()) Item.MaterialSwaps.Add(Object.ModelSwap);
			if (!Ref.MaterialSwap.IsNull()) Item.MaterialSwaps.AddUnique(Ref.MaterialSwap);
			if (Object.bIsLight)
			{
				// Small floor so an offset can't remove a light entirely.
				Item.Light.Radius = uint32(FMath::Max(8.f, float(Item.Light.Radius) + Ref.RadiusOffset));
				Item.Light.Fade = FMath::Max(0.f, Item.Light.Fade + Ref.LightFadeOffset);
				Item.Light.FieldOfView = FMath::Max(0.f, Item.Light.FieldOfView + Ref.LightFovOffset);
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
	// Linked rooms by reference -> index, both ways.
	auto RoomIndex = [&](const FFormKey& Key) { return Out.Rooms.IndexOfByPredicate([&](const FCellRenderList::FRoom& Room) { return Room.Reference == Key; }); };
	for (int32 r = 0; r < Out.Rooms.Num(); ++r)
	{
		for (const FFormKey& Key : RoomLinks[r])
		{
			const int32 Other = RoomIndex(Key);
			if (Other != INDEX_NONE && Other != r)
			{
				Out.Rooms[r].LinkedRooms.AddUnique(Other);
				Out.Rooms[Other].LinkedRooms.AddUnique(r);
			}
		}
	}
	// Portals join rooms by reference; keep those whose rooms are both in this cell.
	for (int32 i = 0; i < PendingPortals.Num(); ++i)
	{
		FCellRenderList::FPortal& Portal = PendingPortals[i];
		Portal.RoomA = Out.Rooms.IndexOfByPredicate([&](const FCellRenderList::FRoom& Room) { return Room.Reference == PortalRooms[i].Key; });
		Portal.RoomB = Out.Rooms.IndexOfByPredicate([&](const FCellRenderList::FRoom& Room) { return Room.Reference == PortalRooms[i].Value; });
		if (Portal.RoomA != INDEX_NONE && Portal.RoomB != INDEX_NONE)
		{
			Out.Portals.Add(Portal);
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

float CEData::WaterVisibilityMeters(const FWaterType& Type, float Clarity)
{
	// 3007 units (the ocean) -> 20 m. Game units are 1.428 cm.
	constexpr float Scale = 20.f / (3007.f * 0.01428f);
	return FMath::Clamp(FMath::Max(Type.FogDepth, 1.f) * 0.01428f * Scale * FMath::Max(Clarity, 0.01f), 0.5f, 40.f);
}

float CEData::WaterExtinctionPerMeter(const FWaterType& Type, float Clarity)
{
	return 3.f / WaterVisibilityMeters(Type, Clarity); // exp(-3) ~ 5% left
}

FVector3f CEData::WaterChannelWeights(const FWaterType& Type)
{
	const FLinearColor C = FLinearColor::FromSRGBColor(Type.UnderwaterColor);
	const FVector3f Natural(1.05f, 0.85f, 1.4f); // blue first (dissolved organics), then red
	FVector3f W(-FMath::Loge(FMath::Max(C.R, 0.005f)), -FMath::Loge(FMath::Max(C.G, 0.005f)), -FMath::Loge(FMath::Max(C.B, 0.005f)));
	W = W / FMath::Max((W.X + W.Y + W.Z) / 3.f, 1e-3f);
	// Exaggerate the type's own bias a little, then the natural one.
	W = FVector3f(FMath::Pow(W.X, 1.5f), FMath::Pow(W.Y, 1.5f), FMath::Pow(W.Z, 1.5f)) * Natural;
	return W / FMath::Max((W.X + W.Y + W.Z) / 3.f, 1e-3f);
}

float FImageSpaceModifier::FCurve::Eval(float Time, float Default) const
{
	if (Keys.IsEmpty()) return Default;
	if (Time <= Keys[0].X) return Keys[0].Y;
	for (int32 i = 1; i < Keys.Num(); ++i)
	{
		if (Time <= Keys[i].X)
		{
			const float Span = Keys[i].X - Keys[i - 1].X;
			return Span > 0.f ? FMath::Lerp(Keys[i - 1].Y, Keys[i].Y, (Time - Keys[i - 1].X) / Span) : Keys[i].Y;
		}
	}
	return Keys.Last().Y;
}

FLinearColor FImageSpaceModifier::EvalColor(const TArray<FColorKey>& Keys, float Time, const FLinearColor& Default)
{
	if (Keys.IsEmpty()) return Default;
	if (Time <= Keys[0].Time) return Keys[0].Color;
	for (int32 i = 1; i < Keys.Num(); ++i)
	{
		if (Time <= Keys[i].Time)
		{
			const float Span = Keys[i].Time - Keys[i - 1].Time;
			return Span > 0.f ? FMath::Lerp(Keys[i - 1].Color, Keys[i].Color, (Time - Keys[i - 1].Time) / Span) : Keys[i].Color;
		}
	}
	return Keys.Last().Color;
}

void FImageSpaceModifier::ApplyTo(FImageSpace& Space, float Seconds, float Strength) const
{
	Strength = FMath::Clamp(Strength, 0.f, 1.f);
	if (Strength <= 0.f) return;
	// Curves run over 0..1 of the duration; a held modifier stays at its start.
	const float T = bAnimated && Duration > 0.f ? FMath::Clamp(Seconds / Duration, 0.f, 1.f) : 0.f;
	auto Change = [&](float& Value, int32 Index)
	{
		const float Changed = Value * Mult[Index].Eval(T, 1.f) + Add[Index].Eval(T, 0.f);
		Value = FMath::Lerp(Value, Changed, Strength);
	};
	Change(Space.EyeAdaptSpeed, 0);
	Change(Space.BloomThreshold, 2);
	Change(Space.BloomScale, 3);
	Change(Space.ExposureMax, 4);
	Change(Space.ExposureMin, 5);
	Change(Space.SunlightScale, 6);
	Change(Space.SkyScale, 7);
	Change(Space.Saturation, 0x11);
	Change(Space.Brightness, 0x12);
	Change(Space.Contrast, 0x13);
	Space.Saturation = FMath::Max(Space.Saturation, 0.f);
	Space.Brightness = FMath::Max(Space.Brightness, 0.f);
	Space.Contrast = FMath::Max(Space.Contrast, 0.f);
	// Tint: the picture's brightness in the colour, by its alpha (night vision's green, thermal's red): as much grey,
	// times the colour at the same brightness (a straight multiply by a dark red turned a night scene black).
	const FLinearColor Tinted = EvalColor(Tint, T, FLinearColor(1.f, 1.f, 1.f, 0.f));
	if (const float A = FMath::Clamp(Tinted.A, 0.f, 1.f) * Strength; A > 0.f)
	{
		const float Luminance = FMath::Max(0.2126f * Tinted.R + 0.7152f * Tinted.G + 0.0722f * Tinted.B, 0.01f);
		const FLinearColor Colour(Tinted.R / Luminance, Tinted.G / Luminance, Tinted.B / Luminance, 1.f);
		Space.Gain = FMath::Lerp(Space.Gain, Space.Gain * Colour, A);
		Space.Saturation *= 1.f - A;
	}
	const FLinearColor Faded = EvalColor(Fade, T, FLinearColor(0.f, 0.f, 0.f, 0.f));
	if (const float A = FMath::Clamp(Faded.A, 0.f, 1.f) * Strength; A > 0.f)
	{
		const float Total = 1.f - (1.f - Space.FadeAmount) * (1.f - A);
		Space.Fade = FMath::Lerp(Space.Fade, FLinearColor(Faded.R, Faded.G, Faded.B, 1.f), A / Total);
		Space.FadeAmount = Total;
	}
}

bool CEData::DecodeImageSpaceModifier(const FRecordData& R, FImageSpaceModifier& Out)
{
	Out = FImageSpaceModifier();
	if (R.Type != MakeTag("IMAD")) return false;
	Out.Form = R.Form;
	Out.EditorId = R.GetString(MakeTag("EDID"));
	uint32 Animated = 0;
	R.Read(MakeTag("DNAM"), 0, Animated);
	Out.bAnimated = (Animated & 1) != 0;
	R.Read(MakeTag("DNAM"), 4, Out.Duration);
	auto Curve = [&R](uint32 Field, FImageSpaceModifier::FCurve& Into)
	{
		const TConstArrayView<uint8> B = R.Get(Field);
		for (int32 o = 0; o + 8 <= B.Num(); o += 8)
		{
			FVector2f Key;
			FMemory::Memcpy(&Key, B.GetData() + o, 8);
			Into.Keys.Add(Key);
		}
	};
	auto Colors = [&R](uint32 Field, TArray<FImageSpaceModifier::FColorKey>& Into)
	{
		const TConstArrayView<uint8> B = R.Get(Field);
		for (int32 o = 0; o + 20 <= B.Num(); o += 20)
		{
			float F[5];
			FMemory::Memcpy(F, B.GetData() + o, 20);
			Into.Add({ F[0], FLinearColor(F[1], F[2], F[3], F[4]) });
		}
	};
	// Fields "\x00IAD".."\x14IAD" (multipliers) and "@IAD".."TIAD" (addends), the first byte the value's index.
	constexpr uint32 Iad = uint32('I') << 8 | uint32('A') << 16 | uint32('D') << 24;
	for (int32 i = 0; i < FImageSpaceModifier::NumValues; ++i)
	{
		Curve(Iad | uint32(i), Out.Mult[i]);
		Curve(Iad | uint32(i + 0x40), Out.Add[i]);
	}
	Colors(MakeTag("TNAM"), Out.Tint);
	Colors(MakeTag("NAM3"), Out.Fade);
	return true;
}
