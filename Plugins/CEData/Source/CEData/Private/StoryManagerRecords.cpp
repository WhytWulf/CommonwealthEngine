// SPDX-License-Identifier: MIT
#include "CEData/StoryManagerRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

namespace StoryManagerDetail
{
	constexpr uint32 SmTag(const char (&S)[5]) { return CEData::MakeTag(S); }
	template <typename V>
	V SmRead(const FRecordData& R, int32 Field, int32 Offset = 0, V Default = V())
	{
		const FRecordData::FField& F = R.Fields[Field];
		V Out = Default;
		if (Offset + int32(sizeof(V)) <= int32(F.Size)) FMemory::Memcpy(&Out, R.Data.GetData() + F.Offset + Offset, sizeof(V));
		return Out;
	}
}
using namespace StoryManagerDetail;

bool CEData::DecodeStoryNode(const FRecordData& R, FStoryNode& Out)
{
	Out = FStoryNode();
	if (R.Type == SmTag("SMEN")) Out.Kind = FStoryNode::EKind::Event;
	else if (R.Type == SmTag("SMBN")) Out.Kind = FStoryNode::EKind::Branch;
	else if (R.Type == SmTag("SMQN")) Out.Kind = FStoryNode::EKind::Quest;
	else return false;
	auto Form = [&R](int32 Field)
	{
		const uint32 Id = SmRead<uint32>(R, Field);
		return Id ? R.ResolveFormId(Id) : FFormKey();
	};
	CEData::DecodeConditions(R, Out.Conditions);
	for (int32 i = 0; i < R.Fields.Num(); ++i)
	{
		switch (R.Fields[i].Tag)
		{
		case SmTag("EDID"):
		{
			const FRecordData::FField& F = R.Fields[i];
			const ANSICHAR* Text = reinterpret_cast<const ANSICHAR*>(R.Data.GetData() + F.Offset);
			int32 Length = 0;
			while (Length < int32(F.Size) && Text[Length]) ++Length;
			Out.EditorId = FString(Length, Text);
			break;
		}
		case SmTag("PNAM"): Out.Parent = Form(i); break;
		case SmTag("SNAM"): Out.PreviousSibling = Form(i); break;
		case SmTag("DNAM"):
			Out.NodeFlags = SmRead<uint16>(R, i, 0);
			Out.QuestFlags = SmRead<uint16>(R, i, 2);
			break;
		case SmTag("XNAM"): Out.MaxConcurrent = SmRead<uint32>(R, i); break;
		case SmTag("MNAM"): Out.NumToRun = SmRead<uint32>(R, i); break;
		case SmTag("HNAM"): Out.HoursUntilReset = SmRead<float>(R, i); break;
		case SmTag("ENAM"): Out.EventType = SmRead<uint32>(R, i); break;
		case SmTag("NNAM"): Out.Quests.AddDefaulted_GetRef().Quest = Form(i); break;
		case SmTag("FNAM"): if (Out.Quests.Num()) Out.Quests.Last().Flags = SmRead<uint32>(R, i); break;
		case SmTag("RNAM"): if (Out.Quests.Num()) Out.Quests.Last().HoursUntilReset = SmRead<float>(R, i); break;
		default: break;
		}
	}
	return true;
}
