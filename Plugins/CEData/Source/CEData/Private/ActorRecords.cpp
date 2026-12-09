// SPDX-License-Identifier: MIT
#include "CEData/ActorRecords.h"
#include "CEData/ItemRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEData/NifFile.h"

using CEData::MakeTag;

namespace
{
	FString ModelPath(const FRecordData& R, uint32 Tag)
	{
		const FString Path = R.GetString(Tag);
		return Path.IsEmpty() ? FString() : CEData::MeshDataPath(Path);
	}

	/** The fields in record order, for records whose meaning depends on what came before (RACE's sex markers). */
	template <typename F>
	void ForEachField(const FRecordData& R, F&& Visit)
	{
		for (const FRecordData::FField& Field : R.Fields)
		{
			Visit(Field.Tag, TConstArrayView<uint8>(R.Data.GetData() + Field.Offset, Field.Size));
		}
	}

	FString StringOf(TConstArrayView<uint8> Bytes)
	{
		FString Out;
		for (const uint8 C : Bytes)
		{
			if (C == 0) break;
			Out.AppendChar(TCHAR(C));
		}
		return Out;
	}

	uint32 FirstWord(TConstArrayView<uint8> Bytes)
	{
		uint32 V = 0;
		if (Bytes.Num() >= 4) FMemory::Memcpy(&V, Bytes.GetData(), 4);
		return V;
	}
}

bool CEData::DecodeRace(const FRecordData& R, FRaceInfo& Out)
{
	if (R.Type != MakeTag("RACE")) return false;
	Out = FRaceInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	Out.Skin = R.GetFormKey(MakeTag("WNAM"));
	Out.SubgraphTemplateRace = R.GetFormKey(MakeTag("SRAC"));
	Out.SubgraphAdditiveRace = R.GetFormKey(MakeTag("SADD"));
	R.Read(MakeTag("DATA"), 32, Out.Flags);
	Out.bFlies = !R.GetFormKey(MakeTag("FLMV")).IsNull();
	R.Read(MakeTag("DATA"), 8, Out.DefaultWeights[0]);
	R.Read(MakeTag("DATA"), 20, Out.DefaultWeights[1]);
	auto Forms = [&R](const char (&Tag)[5], TArray<FFormKey>& List)
	{
		const uint32 T = MakeTag(Tag);
		for (int32 i = 0; i < R.Count(T); ++i)
		{
			uint32 Id = 0;
			if (R.Read(T, 0, Id, i) && Id != 0) List.Add(R.ResolveFormId(Id));
		}
	};
	Forms("RPRM", Out.Presets[0]);
	Forms("RPRF", Out.Presets[1]);
	Forms("AHCM", Out.HairColors[0]);
	Forms("AHCF", Out.HairColors[1]);
	// MNAM / FNAM are empty markers: the ANAM (skeleton) after each belongs to that sex, and after the NAM3 marker the
	// MODL after each is that sex's behaviour project.
	int32 Sex = -1;
	bool bBehaviorGraphs = false;
	// Subgraph data: SAKD* SGNM SAPT* STKD* SRAF, the flags closing each entry.
	FRaceSubgraph* Subgraph = nullptr;
	auto Current = [&]() -> FRaceSubgraph& { if (!Subgraph) Subgraph = &Out.Subgraphs.AddDefaulted_GetRef(); return *Subgraph; };
	auto Form = [&](TConstArrayView<uint8> Bytes) { return R.ResolveFormId(FirstWord(Bytes)); };
	// Bone data: BSMP <sex> then BSMB name / BSMS (thin, muscular, fat vec3s) pairs; BMMP <sex> starts range data, whose
	// BSMB / BSMS pairs mean something else.
	int32 ScaleSex = -1;
	FName ScaleBone;
	// Head data: an empty NAM0 then MNAM / FNAM says whose; morph groups (MPGN, then MPPI MPPN MPPM MPPT MPPF per
	// preset) belong to it. Sliders (MSID MSM0 MSM1) are shared.
	Out.SourcePlugin = R.Plugin;
	bool bHeadData = false;
	int32 HeadSex = -1;
	FRaceTintGroup* TintGroup = nullptr;
	FRaceTintOption* Tint = nullptr;
	bool bTintName = false;
	ForEachField(R, [&](uint32 Tag, TConstArrayView<uint8> Bytes)
	{
		if (Tag == MakeTag("NAM0") && Bytes.Num() == 0) { bHeadData = true; HeadSex = -1; TintGroup = nullptr; Tint = nullptr; return; }
		if (bHeadData && Tag == MakeTag("MNAM") && Bytes.Num() == 0) { HeadSex = 0; return; }
		if (bHeadData && Tag == MakeTag("FNAM") && Bytes.Num() == 0) { HeadSex = 1; return; }
		if (Tag == MakeTag("MPGN") && HeadSex >= 0) { Out.MorphGroups[HeadSex].AddDefaulted_GetRef().Name = StringOf(Bytes); return; }
		FRaceMorphGroup* Group = HeadSex >= 0 && Out.MorphGroups[HeadSex].Num() ? &Out.MorphGroups[HeadSex].Last() : nullptr;
		if (Tag == MakeTag("MPPI") && Group) { Group->Presets.AddDefaulted_GetRef().Id = FirstWord(Bytes); return; }
		FRaceMorphPreset* Preset = Group && Group->Presets.Num() ? &Group->Presets.Last() : nullptr;
		if (Tag == MakeTag("MPPN") && Preset) { Preset->NameId = FirstWord(Bytes); Preset->NameText = Bytes.Num() > 4 ? StringOf(Bytes) : FString(); return; }
		if (Tag == MakeTag("MPPM") && Preset) { Preset->Morph = StringOf(Bytes); return; }
		if (Tag == MakeTag("MPPT") && Preset) { Preset->Texture = R.ResolveFormId(FirstWord(Bytes)); return; }
		if (Tag == MakeTag("MPPF") && Preset) { Preset->Flags = Bytes.Num() ? Bytes[0] : 0; return; }
		// Tint groups: TTGP opens a group, except straight after a TETI where it names the option; TTGE closes it.
		if (HeadSex >= 0 && Tag == MakeTag("TTGP"))
		{
			if (bTintName && Tint) { Tint->NameId = FirstWord(Bytes); Tint->NameText = Bytes.Num() > 4 ? StringOf(Bytes) : FString(); bTintName = false; return; }
			TintGroup = &Out.TintGroups[HeadSex].AddDefaulted_GetRef();
			TintGroup->NameId = FirstWord(Bytes);
			TintGroup->NameText = Bytes.Num() > 4 ? StringOf(Bytes) : FString();
			Tint = nullptr;
			return;
		}
		if (HeadSex >= 0 && Tag == MakeTag("TTGE")) { if (TintGroup) TintGroup->Category = FirstWord(Bytes); TintGroup = nullptr; Tint = nullptr; return; }
		if (TintGroup && Tag == MakeTag("TETI") && Bytes.Num() >= 4)
		{
			Tint = &TintGroup->Options.AddDefaulted_GetRef();
			Tint->Slot = uint16(Bytes[0] | (Bytes[1] << 8));
			Tint->Index = uint16(Bytes[2] | (Bytes[3] << 8));
			bTintName = true;
			return;
		}
		if (Tint)
		{
			if (Tag == MakeTag("TTEF") && Bytes.Num() >= 2) { Tint->Flags = uint16(Bytes[0] | (Bytes[1] << 8)); return; }
			if (Tag == MakeTag("TTET")) { const FString T = StringOf(Bytes); Tint->Textures.Add(T.IsEmpty() ? FString() : CEData::TextureDataPath(T)); return; }
			if (Tag == MakeTag("TTEB")) { Tint->Blend = ETintBlend(FMath::Min<uint32>(FirstWord(Bytes), 4)); return; }
			if (Tag == MakeTag("TTED") && Bytes.Num() >= 4) { FMemory::Memcpy(&Tint->Default, Bytes.GetData(), 4); return; }
			if (Tag == MakeTag("TTEC"))
			{
				for (int32 At = 0; At + 14 <= Bytes.Num(); At += 14)
				{
					FRaceTintTemplate& T = Tint->Templates.AddDefaulted_GetRef();
					uint32 Id = 0, Blend = 0;
					FMemory::Memcpy(&Id, Bytes.GetData() + At, 4);
					FMemory::Memcpy(&T.Alpha, Bytes.GetData() + At + 4, 4);
					T.Index = uint16(Bytes[At + 8] | (Bytes[At + 9] << 8));
					FMemory::Memcpy(&Blend, Bytes.GetData() + At + 10, 4);
					T.Color = R.ResolveFormId(Id);
					T.Blend = ETintBlend(FMath::Min<uint32>(Blend, 4));
				}
				return;
			}
		}
		if (Tag == MakeTag("MSID")) { Out.MorphSliders.AddDefaulted_GetRef().Id = FirstWord(Bytes); return; }
		if (Tag == MakeTag("MSM0") && Out.MorphSliders.Num()) { Out.MorphSliders.Last().Minus = StringOf(Bytes); return; }
		if (Tag == MakeTag("MSM1") && Out.MorphSliders.Num()) { Out.MorphSliders.Last().Plus = StringOf(Bytes); return; }
		if (Tag == MakeTag("BSMP")) { ScaleSex = FMath::Clamp<int32>(FirstWord(Bytes), 0, 1); return; }
		if (Tag == MakeTag("BMMP")) { ScaleSex = -1; return; }
		if (Tag == MakeTag("BSMB")) { ScaleBone = FName(*StringOf(Bytes)); return; }
		if (Tag == MakeTag("BSMS"))
		{
			if (ScaleSex >= 0 && !ScaleBone.IsNone() && Bytes.Num() >= 36)
			{
				FRaceBoneScale& S = Out.BoneScales[ScaleSex].AddDefaulted_GetRef();
				S.Bone = ScaleBone;
				FMemory::Memcpy(&S.Thin, Bytes.GetData(), 12);
				FMemory::Memcpy(&S.Muscular, Bytes.GetData() + 12, 12);
				FMemory::Memcpy(&S.Fat, Bytes.GetData() + 24, 12);
			}
			ScaleBone = NAME_None;
			return;
		}
		if (Tag == MakeTag("MNAM") && Bytes.Num() == 0) Sex = 0;
		else if (Tag == MakeTag("FNAM") && Bytes.Num() == 0) Sex = 1;
		else if (Tag == MakeTag("NAM3") && Bytes.Num() == 0) { bBehaviorGraphs = true; Sex = -1; }
		else if (Tag == MakeTag("ANAM") && Sex >= 0 && !bBehaviorGraphs)
		{
			const FString Path = StringOf(Bytes);
			FString& Target = Sex == 0 ? Out.MaleSkeleton : Out.FemaleSkeleton;
			if (Target.IsEmpty() && !Path.IsEmpty()) Target = CEData::MeshDataPath(Path);
		}
		else if (Tag == MakeTag("MODL") && Sex >= 0 && bBehaviorGraphs)
		{
			FString& Target = Sex == 0 ? Out.MaleBehaviorGraph : Out.FemaleBehaviorGraph;
			if (Target.IsEmpty()) Target = StringOf(Bytes);
		}
		else if (Tag == MakeTag("SAKD")) Current().ActorKeywords.Add(Form(Bytes));
		else if (Tag == MakeTag("SGNM")) Current().BehaviorGraph = StringOf(Bytes);
		else if (Tag == MakeTag("SAPT")) Current().AnimationPaths.Add(StringOf(Bytes));
		else if (Tag == MakeTag("STKD")) Current().TargetKeywords.Add(Form(Bytes));
		else if (Tag == MakeTag("SRAF"))
		{
			FRaceSubgraph& S = Current();
			const uint32 Flags = FirstWord(Bytes);
			S.Role = FRaceSubgraph::ERole(FMath::Min<uint32>(Flags & 0xFFFF, 4));
			S.bFirstPerson = (Flags >> 16) == 1;
			Subgraph = nullptr;
		}
	});
	return true;
}

bool CEData::DecodeArmor(const FRecordData& R, FArmorInfo& Out)
{
	if (R.Type != MakeTag("ARMO")) return false;
	Out = FArmorInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	R.Read(MakeTag("BOD2"), 0, Out.Slots);
	// Armatures: INDX (addon index) then MODL (the ARMA form).
	const bool bIndexed = R.Count(MakeTag("INDX")) == R.Count(MakeTag("MODL"));
	for (int32 i = 0; i < R.Count(MakeTag("MODL")); ++i)
	{
		uint32 Id = 0;
		uint16 Index = 0;
		if (bIndexed) R.Read(MakeTag("INDX"), 0, Index, i);
		if (R.Read(MakeTag("MODL"), 0, Id, i) && Id != 0)
		{
			Out.Addons.Add(R.ResolveFormId(Id));
			Out.AddonIndices.Add(Index);
		}
	}
	return true;
}

bool CEData::DecodeArmorAddon(const FRecordData& R, FArmorAddonInfo& Out)
{
	if (R.Type != MakeTag("ARMA")) return false;
	Out = FArmorAddonInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	R.Read(MakeTag("BOD2"), 0, Out.Slots);
	Out.Race = R.GetFormKey(MakeTag("RNAM"));
	Out.Models.Male = ModelPath(R, MakeTag("MOD2"));
	Out.Models.Female = ModelPath(R, MakeTag("MOD3"));
	Out.Models.MaleFirstPerson = ModelPath(R, MakeTag("MOD4"));
	Out.Models.FemaleFirstPerson = ModelPath(R, MakeTag("MOD5"));
	Out.SkinTexture[0] = R.GetFormKey(MakeTag("NAM0"));
	Out.SkinTexture[1] = R.GetFormKey(MakeTag("NAM1"));
	Out.ArtObject = R.GetFormKey(MakeTag("ONAM"));
	for (int32 i = 0; i < R.Count(MakeTag("MODL")); ++i)
	{
		uint32 Id = 0;
		if (R.Read(MakeTag("MODL"), 0, Id, i) && Id != 0) Out.AdditionalRaces.Add(R.ResolveFormId(Id));
	}
	return true;
}

bool CEData::DecodeIdle(const FRecordData& R, FIdleInfo& Out)
{
	if (R.Type != MakeTag("IDLE")) return false;
	Out = FIdleInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	Out.BehaviorGraph = R.GetString(MakeTag("DNAM"));
	Out.Event = R.GetString(MakeTag("ENAM"));
	Out.AnimationFile = ModelPath(R, MakeTag("GNAM"));
	uint32 Parent = 0, Previous = 0;
	if (R.Read(MakeTag("ANAM"), 0, Parent) && Parent) Out.Parent = R.ResolveFormId(Parent);
	if (R.Read(MakeTag("ANAM"), 4, Previous) && Previous) Out.PreviousSibling = R.ResolveFormId(Previous);
	R.Read(MakeTag("DATA"), 0, Out.LoopMin);
	R.Read(MakeTag("DATA"), 1, Out.LoopMax);
	R.Read(MakeTag("DATA"), 2, Out.Flags);
	R.Read(MakeTag("DATA"), 4, Out.ReplayDelay);
	Out.NumConditions = R.Count(MakeTag("CTDA"));
	CEData::DecodeConditions(R, Out.Conditions);
	return true;
}

bool CEData::DecodeFurniture(const FRecordData& R, FFurnitureInfo& Out)
{
	if (R.Type != MakeTag("FURN")) return false;
	Out = FFurnitureInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	Out.Model = ModelPath(R, MakeTag("MODL"));
	const TConstArrayView<uint8> Keywords = R.Get(MakeTag("KWDA"));
	for (int32 At = 0; At + 4 <= Keywords.Num(); At += 4)
	{
		uint32 Id = 0;
		FMemory::Memcpy(&Id, Keywords.GetData() + At, 4);
		if (Id) Out.Keywords.Add(R.ResolveFormId(Id));
	}
	R.Read(MakeTag("MNAM"), 0, Out.ActiveMarkers);
	R.Read(MakeTag("WBDT"), 0, Out.BenchType);
	// SNAM: 24 bytes a marker (offset, heading, keyword, entry types, 3 unused); some records (the prewar house's
	// sinks, NPCSinkMarker and NPCSinkFacegenMarker) have 20, without the entry types: those are stood at from the front.
	const TConstArrayView<uint8> Params = R.Get(MakeTag("SNAM"));
	const int32 Markers = FMath::Max(R.Count(MakeTag("FNPR")), FMath::CountBits(uint64(Out.ActiveMarkers & 0xFFFFFF)));
	const int32 Stride = (Params.Num() % 24 != 0 && Params.Num() % 20 == 0) || (Markers > 0 && Params.Num() == Markers * 20 && Params.Num() != Markers * 24) ? 20 : 24;
	for (int32 At = 0; At + Stride <= Params.Num(); At += Stride)
	{
		FFurnitureMarker& M = Out.Markers.AddDefaulted_GetRef();
		FMemory::Memcpy(&M.Offset, Params.GetData() + At, 12);
		FMemory::Memcpy(&M.Heading, Params.GetData() + At + 12, 4);
		uint32 Keyword = 0;
		FMemory::Memcpy(&Keyword, Params.GetData() + At + 16, 4);
		if (Keyword) M.Keyword = R.ResolveFormId(Keyword);
		M.EntryTypes = Stride == 24 ? Params[At + 20] : 0x1;
	}
	// FNPR, one a marker: type (u16) and entry points (u16).
	for (int32 i = 0; i < R.Count(MakeTag("FNPR")); ++i)
	{
		uint16 Type = 0;
		if (R.Read(MakeTag("FNPR"), 0, Type, i) && Out.Markers.IsValidIndex(i)) Out.Markers[i].Type = Type;
	}
	return true;
}

bool CEData::DecodeHeadPart(const FRecordData& R, FHeadPartInfo& Out)
{
	if (R.Type != MakeTag("HDPT")) return false;
	Out = FHeadPartInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	Out.Model = ModelPath(R, MakeTag("MODL"));
	R.Read(MakeTag("DATA"), 0, Out.Flags);
	uint32 Type = 0;
	R.Read(MakeTag("PNAM"), 0, Type);
	Out.Type = Type <= 9 ? EHeadPartType(Type) : EHeadPartType::Misc;
	for (int32 i = 0; i < R.Count(MakeTag("HNAM")); ++i)
	{
		uint32 Id = 0;
		if (R.Read(MakeTag("HNAM"), 0, Id, i) && Id != 0) Out.ExtraParts.Add(R.ResolveFormId(Id));
	}
	Out.ValidRaces = R.GetFormKey(MakeTag("RNAM"));
	Out.TextureSet = R.GetFormKey(MakeTag("TNAM"));
	// NAM0 (part type) then NAM1 (file): type 1 is the expression morphs, 2 the character creation ones.
	uint32 PartType = ~0u;
	ForEachField(R, [&](uint32 Tag, TConstArrayView<uint8> Bytes)
	{
		if (Tag == MakeTag("NAM0")) PartType = FirstWord(Bytes);
		else if (Tag == MakeTag("NAM1") && PartType == 2) Out.ChargenMorphs = StringOf(Bytes);
		else if (Tag == MakeTag("NAM1") && PartType == 1) Out.ExpressionMorphs = StringOf(Bytes);
	});
	return true;
}

bool CEData::DecodeTextureSet(const FRecordData& R, FTextureSetInfo& Out)
{
	if (R.Type != MakeTag("TXST")) return false;
	Out = FTextureSetInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	static const uint32 Tags[8] = { MakeTag("TX00"), MakeTag("TX01"), MakeTag("TX02"), MakeTag("TX03"), MakeTag("TX04"), MakeTag("TX05"), MakeTag("TX06"), MakeTag("TX07") };
	for (int32 i = 0; i < 8; ++i) Out.Textures[i] = TextureDataPath(R.GetString(Tags[i]));
	const FString Material = R.GetString(MakeTag("MNAM"));
	if (!Material.IsEmpty())
	{
		Out.Material = MaterialDataPath(Material);
		if (!Out.Material.StartsWith(TEXT("materials/"))) Out.Material = TEXT("materials/") + Out.Material;
	}
	return true;
}

bool CEData::DecodeColor(const FRecordData& R, FColorInfo& Out)
{
	if (R.Type != MakeTag("CLFM")) return false;
	Out = FColorInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	R.Read(MakeTag("FNAM"), 0, Out.Flags);
	uint8 Rgba[4] = { 255, 255, 255, 255 };
	const TConstArrayView<uint8> C = R.Get(MakeTag("CNAM"));
	if (C.Num() >= 4)
	{
		FMemory::Memcpy(Rgba, C.GetData(), 4);
		FMemory::Memcpy(&Out.RemapIndex, C.GetData(), 4);
	}
	Out.Color = FColor(Rgba[0], Rgba[1], Rgba[2], 255);
	return true;
}

bool CEData::DecodeFormList(const FRecordData& R, TArray<FFormKey>& Out)
{
	if (R.Type != MakeTag("FLST")) return false;
	Out.Reset();
	for (int32 i = 0; i < R.Count(MakeTag("LNAM")); ++i)
	{
		uint32 Id = 0;
		if (R.Read(MakeTag("LNAM"), 0, Id, i) && Id != 0) Out.Add(R.ResolveFormId(Id));
	}
	return true;
}

bool CEData::DecodeNpc(const FRecordData& R, FNpcInfo& Out)
{
	if (R.Type != MakeTag("NPC_")) return false;
	Out = FNpcInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	uint32 Flags = 0;
	R.Read(MakeTag("ACBS"), 0, Flags);
	Out.bFemale = (Flags & 0x1) != 0;
	Out.Race = R.GetFormKey(MakeTag("RNAM"));
	Out.Skin = R.GetFormKey(MakeTag("WNAM"));
	Out.DefaultOutfit = R.GetFormKey(MakeTag("DOFT"));
	for (int32 i = 0; i < R.Count(MakeTag("PNAM")); ++i)
	{
		uint32 Id = 0;
		if (R.Read(MakeTag("PNAM"), 0, Id, i) && Id != 0) Out.HeadParts.Add(R.ResolveFormId(Id));
	}
	FVector3f W;
	// (Creatures' records say FLT_MAX for each: no body shape. Kept at the default then.)
	if (R.Read(MakeTag("MWGT"), 0, W) && FMath::IsFinite(W.X) && FMath::IsFinite(W.Y) && FMath::IsFinite(W.Z)
		&& FMath::Abs(W.X) < 100.f && FMath::Abs(W.Y) < 100.f && FMath::Abs(W.Z) < 100.f) Out.Weights = W;
	R.Read(MakeTag("ACBS"), 14, Out.TemplateFlags);
	CEData::DecodeDefaultTemplateMods(R, Out.TemplateMods);
	Out.DefaultTemplate = R.GetFormKey(MakeTag("TPLT"));
	const TConstArrayView<uint8> Templates = R.Get(MakeTag("TPTA"));
	for (int32 At = 0; At + 4 <= Templates.Num(); At += 4)
	{
		uint32 Id = 0;
		FMemory::Memcpy(&Id, Templates.GetData() + At, 4);
		Out.TemplateActors.Add(Id ? R.ResolveFormId(Id) : FFormKey());
	}
	const TConstArrayView<uint8> Keywords = R.Get(MakeTag("KWDA"));
	for (int32 At = 0; At + 4 <= Keywords.Num(); At += 4)
	{
		uint32 Id = 0;
		FMemory::Memcpy(&Id, Keywords.GetData() + At, 4);
		if (Id) Out.Keywords.Add(R.ResolveFormId(Id));
	}
	for (int32 i = 0; i < R.Count(MakeTag("PKID")); ++i)
	{
		uint32 Id = 0;
		if (R.Read(MakeTag("PKID"), 0, Id, i) && Id != 0) Out.Packages.Add(R.ResolveFormId(Id));
	}
	Out.DefaultPackageList = R.GetFormKey(MakeTag("DPLT"));
	Out.HairColor = R.GetFormKey(MakeTag("HCLF"));
	Out.FaceTextureSet = R.GetFormKey(MakeTag("FTST"));
	{
		const TConstArrayView<uint8> Keys = R.Get(MakeTag("MSDK"));
		const TConstArrayView<uint8> Values = R.Get(MakeTag("MSDV"));
		for (int32 i = 0; i + 4 <= Keys.Num() && i + 4 <= Values.Num(); i += 4)
		{
			uint32 Key = 0;
			float Value = 0.f;
			FMemory::Memcpy(&Key, Keys.GetData() + i, 4);
			FMemory::Memcpy(&Value, Values.GetData() + i, 4);
			Out.Morphs.Emplace(Key, Value);
		}
		R.Read(MakeTag("FMIN"), 0, Out.MorphIntensity);
	}
	{
		uint32 Region = 0;
		bool bHaveRegion = false;
		ForEachField(R, [&](uint32 Tag, TConstArrayView<uint8> Bytes)
		{
			if (Tag == MakeTag("TETI") && Bytes.Num() >= 4) { Out.Tints.AddDefaulted_GetRef().Index = uint16(Bytes[2] | (Bytes[3] << 8)); }
			else if (Tag == MakeTag("TEND") && Out.Tints.Num() && Bytes.Num() >= 1)
			{
				FNpcInfo::FTint& T = Out.Tints.Last();
				T.Value = Bytes[0] / 100.f;
				if (Bytes.Num() >= 5) T.Color = FColor(Bytes[1], Bytes[2], Bytes[3], Bytes[4]);
				if (Bytes.Num() >= 7) T.Template = int16(Bytes[5] | (Bytes[6] << 8));
			}
			else if (Tag == MakeTag("FMRI")) { Region = FirstWord(Bytes); bHaveRegion = true; }
			else if (Tag == MakeTag("FMRS") && bHaveRegion && Bytes.Num() >= 28)
			{
				float F[7];
				FMemory::Memcpy(F, Bytes.GetData(), sizeof(F));
				FFaceRegionValue& V = Out.FaceRegions.AddDefaulted_GetRef();
				V.Id = Region;
				V.Position = FVector3f(F[0], F[1], F[2]);
				V.Rotation = FVector3f(F[3], F[4], F[5]);
				V.Scale = F[6];
				bHaveRegion = false;
			}
		});
	}
	return true;
}

bool CEData::DecodeIdleMarker(const FRecordData& R, FIdleMarkerInfo& Out)
{
	if (R.Type != MakeTag("IDLM")) return false;
	Out = FIdleMarkerInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	R.Read(MakeTag("IDLF"), 0, Out.Flags);
	R.Read(MakeTag("IDLT"), 0, Out.Timer);
	auto Forms = [&](uint32 Tag, TArray<FFormKey>& Into)
	{
		const TConstArrayView<uint8> Data = R.Get(Tag);
		for (int32 At = 0; At + 4 <= Data.Num(); At += 4)
		{
			uint32 Id = 0;
			FMemory::Memcpy(&Id, Data.GetData() + At, 4);
			if (Id) Into.Add(R.ResolveFormId(Id));
		}
	};
	Forms(MakeTag("IDLA"), Out.Idles);
	Forms(MakeTag("KWDA"), Out.Keywords);
	return true;
}

bool CEData::DecodeOutfit(const FRecordData& R, TArray<FFormKey>& OutItems)
{
	if (R.Type != MakeTag("OTFT")) return false;
	OutItems.Reset();
	const TConstArrayView<uint8> Items = R.Get(MakeTag("INAM"));
	for (int32 At = 0; At + 4 <= Items.Num(); At += 4)
	{
		uint32 Id = 0;
		FMemory::Memcpy(&Id, Items.GetData() + At, 4);
		if (Id) OutItems.Add(R.ResolveFormId(Id));
	}
	return true;
}

bool CEData::DecodeEncounterZone(const FRecordData& R, FEncounterZoneInfo& Out)
{
	if (R.Type != MakeTag("ECZN")) return false;
	Out = FEncounterZoneInfo();
	// DATA: owner, location (form ids), rank (i8), min level (i8), flags (u8), max level (i8).
	uint32 Owner = 0, Location = 0;
	int8 Min = 0, Max = 0;
	R.Read(MakeTag("DATA"), 0, Owner);
	R.Read(MakeTag("DATA"), 4, Location);
	R.Read(MakeTag("DATA"), 9, Min);
	R.Read(MakeTag("DATA"), 10, Out.Flags);
	R.Read(MakeTag("DATA"), 11, Max);
	if (Owner) Out.Owner = R.ResolveFormId(Owner);
	if (Location) Out.Location = R.ResolveFormId(Location);
	Out.MinLevel = FMath::Max<int32>(0, Min);
	Out.MaxLevel = FMath::Max<int32>(0, Max);
	return true;
}

bool CEData::DecodeLeveledList(const FRecordData& R, FLeveledList& Out)
{
	if (R.Type != MakeTag("LVLN") && R.Type != MakeTag("LVLI")) return false;
	Out = FLeveledList();
	R.Read(MakeTag("LVLF"), 0, Out.Flags);
	R.Read(MakeTag("LVLD"), 0, Out.ChanceNone);
	Out.ChanceNone = FMath::Min<uint8>(Out.ChanceNone, 100);
	// LVLO: level (u16), 2 unused, form, count (u16), chance none, unused.
	for (int32 i = 0; i < R.Count(MakeTag("LVLO")); ++i)
	{
		FLeveledList::FEntry Entry;
		uint32 Id = 0;
		R.Read(MakeTag("LVLO"), 0, Entry.Level, i);
		R.Read(MakeTag("LVLO"), 4, Id, i);
		R.Read(MakeTag("LVLO"), 8, Entry.Count, i);
		R.Read(MakeTag("LVLO"), 10, Entry.ChanceNone, i);
		Entry.ChanceNone = FMath::Min<uint8>(Entry.ChanceNone, 100);
		if (!Id) continue;
		Entry.Form = R.ResolveFormId(Id);
		Out.Entries.Add(Entry);
	}
	return true;
}
