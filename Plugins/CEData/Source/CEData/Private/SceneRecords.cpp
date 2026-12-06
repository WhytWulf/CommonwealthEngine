// SPDX-License-Identifier: MIT
#include "CEData/SceneRecords.h"
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"

namespace SceneRecordsDetail
{
	template <typename T>
	T ScnGet(TConstArrayView<uint8> B, int32 At, T Default = T())
	{
		T V = Default;
		if (At + int32(sizeof(T)) <= B.Num()) FMemory::Memcpy(&V, B.GetData() + At, sizeof(T));
		return V;
	}
	FString ScnText(TConstArrayView<uint8> B)
	{
		int32 Len = 0;
		while (Len < B.Num() && B[Len]) ++Len;
		return FString(Len, reinterpret_cast<const ANSICHAR*>(B.GetData()));
	}
}
using namespace SceneRecordsDetail;
using CEData::MakeTag;

bool CEData::DecodeScene(const FRecordData& R, FSceneRecord& Out)
{
	if (R.Type != MakeTag("SCEN")) return false;
	Out = FSceneRecord();
	enum class ESection : uint8 { Header, Phase, Actor, Action, Footer } Section = ESection::Header;
	// Within a phase: 0 start conditions, 1 completion conditions, 2 after.
	int32 PhaseConditions = 0;
	int32 ConditionsFrom = INDEX_NONE;
	bool bActionPhasesRead = false;
	FSceneRecord::FStartScene* StartScene = nullptr;
	auto Flush = [&](int32 End)
	{
		if (ConditionsFrom == INDEX_NONE) return;
		if (Section == ESection::Phase && Out.Phases.Num())
		{
			DecodeConditions(R, ConditionsFrom, End, PhaseConditions == 0 ? Out.Phases.Last().StartConditions : Out.Phases.Last().CompletionConditions);
		}
		ConditionsFrom = INDEX_NONE;
	};
	for (int32 i = 0; i < R.Fields.Num(); ++i)
	{
		const FRecordData::FField& F = R.Fields[i];
		const TConstArrayView<uint8> B(R.Data.GetData() + F.Offset, F.Size);
		const uint32 Tag = F.Tag;
		if (Tag == MakeTag("CTDA") || Tag == MakeTag("CIS1") || Tag == MakeTag("CIS2"))
		{
			if (Tag == MakeTag("CTDA") && ConditionsFrom == INDEX_NONE) ConditionsFrom = i;
			continue;
		}
		Flush(i);
		if (Tag == MakeTag("EDID")) { Out.EditorId = ScnText(B); continue; }
		if (Tag == MakeTag("KWDA"))
		{
			for (int32 k = 0; k + 4 <= B.Num(); k += 4) if (const uint32 Id = ScnGet<uint32>(B, k)) Out.Keywords.Add(R.ResolveFormId(Id));
			continue;
		}
		if (Section == ESection::Header && Tag == MakeTag("FNAM")) { Out.Flags = ScnGet<uint32>(B, 0); continue; }
		if (Tag == MakeTag("HNAM"))
		{
			if (Section != ESection::Phase) { Section = ESection::Phase; Out.Phases.AddDefaulted(); PhaseConditions = 0; }
			else Section = ESection::Header; // the phase's end marker
			continue;
		}
		if (Section == ESection::Phase)
		{
			FSceneRecord::FPhase& P = Out.Phases.Last();
			if (Tag == MakeTag("NAM0")) P.Name = ScnText(B);
			else if (Tag == MakeTag("NEXT")) ++PhaseConditions;
			else if (Tag == MakeTag("SCQS")) { P.StageOnStart = ScnGet<int16>(B, 0, -1); P.StageOnCompletion = ScnGet<int16>(B, 2, -1); }
			continue;
		}
		if (Tag == MakeTag("ANAM"))
		{
			if (F.Size >= 2)
			{
				Section = ESection::Action;
				FSceneRecord::FAction& A = Out.Actions.AddDefaulted_GetRef();
				A.Type = FSceneRecord::EAction(ScnGet<uint16>(B, 0));
				bActionPhasesRead = false;
				StartScene = nullptr;
			}
			else Section = ESection::Footer;
			continue;
		}
		if (Section == ESection::Action)
		{
			FSceneRecord::FAction& A = Out.Actions.Last();
			auto Form = [&] { const uint32 Id = ScnGet<uint32>(B, 0); return Id ? R.ResolveFormId(Id) : FFormKey(); };
			if (Tag == MakeTag("NAM0")) A.Name = ScnText(B);
			else if (Tag == MakeTag("ALID")) A.Alias = ScnGet<int32>(B, 0, -1);
			else if (Tag == MakeTag("INAM")) A.Index = ScnGet<uint32>(B, 0);
			else if (Tag == MakeTag("FNAM")) A.Flags = ScnGet<uint32>(B, 0);
			else if (Tag == MakeTag("SNAM") && !bActionPhasesRead) A.StartPhase = ScnGet<uint32>(B, 0);
			else if (Tag == MakeTag("ENAM")) { A.EndPhase = ScnGet<uint32>(B, 0); bActionPhasesRead = true; }
			else if (Tag == MakeTag("SNAM")) A.TimerMax = ScnGet<float>(B, 0);
			else if (Tag == MakeTag("TNAM")) A.TimerMin = ScnGet<float>(B, 0);
			else if (Tag == MakeTag("SCQS")) A.TimerStage = ScnGet<int16>(B, 0, -1);
			else if (Tag == MakeTag("DATA")) A.Topic = Form();
			else if (Tag == MakeTag("DMAX")) A.LoopMax = ScnGet<float>(B, 0);
			else if (Tag == MakeTag("DMIN")) A.LoopMin = ScnGet<float>(B, 0);
			else if (Tag == MakeTag("PNAM")) { if (const FFormKey P = Form(); !P.IsNull()) A.Packages.Add(P); }
			else if (Tag == MakeTag("PTOP")) A.PlayerTopics[0] = Form();
			else if (Tag == MakeTag("NTOP")) A.PlayerTopics[1] = Form();
			else if (Tag == MakeTag("NETO")) A.PlayerTopics[2] = Form();
			else if (Tag == MakeTag("QTOP")) A.PlayerTopics[3] = Form();
			else if (Tag == MakeTag("NPOT")) A.NpcTopics[0] = Form();
			else if (Tag == MakeTag("NNGT")) A.NpcTopics[1] = Form();
			else if (Tag == MakeTag("NNUT")) A.NpcTopics[2] = Form();
			else if (Tag == MakeTag("NQUT")) A.NpcTopics[3] = Form();
			else if (Tag == MakeTag("DTGT")) A.DialogueTarget = ScnGet<int32>(B, 0, -1);
			else if (Tag == MakeTag("HTID") && A.Type == FSceneRecord::EAction::Radio) A.Sound = Form();
			else if (Tag == MakeTag("LCEP")) { StartScene = &A.StartScenes.AddDefaulted_GetRef(); StartScene->Scene = Form(); }
			else if (Tag == MakeTag("INTT") && StartScene) StartScene->Phase = ScnGet<uint16>(B, 0);
			else if (Tag == MakeTag("SSPN") && StartScene) StartScene->PhaseName = ScnText(B);
			continue;
		}
		if (Tag == MakeTag("ALID")) { Section = ESection::Actor; Out.Actors.AddDefaulted_GetRef().Alias = ScnGet<int32>(B, 0, -1); continue; }
		if (Section == ESection::Actor && Out.Actors.Num())
		{
			if (Tag == MakeTag("LNAM")) Out.Actors.Last().Flags = ScnGet<uint32>(B, 0);
			else if (Tag == MakeTag("DNAM")) Out.Actors.Last().Behaviour = ScnGet<uint32>(B, 0);
			continue;
		}
		if (Tag == MakeTag("PNAM")) { if (const uint32 Id = ScnGet<uint32>(B, 0)) Out.Quest = R.ResolveFormId(Id); }
		else if (Tag == MakeTag("SCQS")) { Out.StageOnBegin = ScnGet<int16>(B, 0, -1); Out.StageOnEnd = ScnGet<int16>(B, 2, -1); }
	}
	Flush(R.Fields.Num());
	return true;
}

bool CEData::DecodeDialogueInfo(const FRecordData& R, bool bLocalized, FDialogueInfo& Out)
{
	if (R.Type != MakeTag("INFO")) return false;
	Out = FDialogueInfo();
	int32 ConditionsFrom = INDEX_NONE;
	for (int32 i = 0; i < R.Fields.Num(); ++i)
	{
		const FRecordData::FField& F = R.Fields[i];
		const TConstArrayView<uint8> B(R.Data.GetData() + F.Offset, F.Size);
		const uint32 Tag = F.Tag;
		auto Form = [&] { const uint32 Id = ScnGet<uint32>(B, 0); return Id ? R.ResolveFormId(Id) : FFormKey(); };
		if (Tag == MakeTag("CTDA") || Tag == MakeTag("CIS1") || Tag == MakeTag("CIS2"))
		{
			if (Tag == MakeTag("CTDA") && ConditionsFrom == INDEX_NONE) ConditionsFrom = i;
			continue;
		}
		if (ConditionsFrom != INDEX_NONE)
		{
			DecodeConditions(R, ConditionsFrom, i, Out.Conditions);
			ConditionsFrom = INDEX_NONE;
		}
		if (Tag == MakeTag("EDID")) Out.EditorId = ScnText(B);
		else if (Tag == MakeTag("ENAM"))
		{
			Out.Flags = ScnGet<uint16>(B, 0);
			// (Hours as a share of a day in 16 bits.)
			if (B.Num() >= 4) Out.ResetHours = float(ScnGet<uint16>(B, 2)) * 24.f / 65535.f;
		}
		else if (Tag == MakeTag("DNAM")) Out.Shared = Form();
		else if (Tag == MakeTag("GNAM")) Out.Group = Form();
		else if (Tag == MakeTag("TRDA"))
		{
			FDialogueInfo::FResponse& Resp = Out.Responses.AddDefaulted_GetRef();
			if (const uint32 Id = ScnGet<uint32>(B, 0); Id && Id != 0xFFFFFFFFu) Resp.Emotion = R.ResolveFormId(Id);
			Resp.Number = ScnGet<uint8>(B, 4, 1);
			if (const uint32 Id = ScnGet<uint32>(B, 5)) Resp.Sound = R.ResolveFormId(Id);
		}
		else if (Tag == MakeTag("NAM1") && Out.Responses.Num()) Out.Responses.Last().Text = ReadText(B, bLocalized);
		else if (Tag == MakeTag("SNAM") && Out.Responses.Num()) Out.Responses.Last().SpeakerIdle = Form();
		else if (Tag == MakeTag("LNAM") && Out.Responses.Num()) Out.Responses.Last().ListenerIdle = Form();
		else if (Tag == MakeTag("RNAM")) Out.Prompt = ReadText(B, bLocalized);
		else if (Tag == MakeTag("ANAM")) Out.Speaker = Form();
		else if (Tag == MakeTag("TSCE")) Out.StartScene = Form();
		else if (Tag == MakeTag("NAM0")) Out.StartScenePhase = ScnText(B);
		else if (Tag == MakeTag("ALFA")) Out.ForcedAlias = ScnGet<int32>(B, 0, -1);
		else if (Tag == MakeTag("TIQS")) { Out.StageOnBegin = ScnGet<int16>(B, 0); Out.StageOnEnd = ScnGet<int16>(B, 2); }
		else if (Tag == MakeTag("INCC") && B.Num() >= 1) Out.Challenge = B[0];
	}
	if (ConditionsFrom != INDEX_NONE) DecodeConditions(R, ConditionsFrom, R.Fields.Num(), Out.Conditions);
	return true;
}

FString CEData::VoiceFilePath(const FFormKey& Info, const FString& VoiceType, int32 Response)
{
	return FString::Printf(TEXT("sound/voice/%s/%s/%08x_%d.fuz"), *Info.Plugin.ToString().ToLower(), *VoiceType.ToLower(), Info.LocalId & 0x00FFFFFFu, Response);
}
