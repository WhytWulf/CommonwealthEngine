// SPDX-License-Identifier: MIT
#include "CEData/Conditions.h"
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"

bool FCondition::Test(float FunctionValue, float Against) const
{
	switch (Compare)
	{
	case ECompare::Equal: return FunctionValue == Against;
	case ECompare::NotEqual: return FunctionValue != Against;
	case ECompare::Greater: return FunctionValue > Against;
	case ECompare::GreaterOrEqual: return FunctionValue >= Against;
	case ECompare::Less: return FunctionValue < Against;
	case ECompare::LessOrEqual: return FunctionValue <= Against;
	}
	return false;
}

void CEData::DecodeConditions(const FRecordData& R, TArray<FCondition>& Out)
{
	DecodeConditions(R, 0, R.Fields.Num(), Out);
}

void CEData::DecodeConditions(const FRecordData& R, int32 FirstField, int32 EndField, TArray<FCondition>& Out)
{
	Out.Reset();
	const uint32 Ctda = MakeTag("CTDA"), Cis1 = MakeTag("CIS1"), Cis2 = MakeTag("CIS2");
	auto String = [&R](const FRecordData::FField& F)
	{
		const ANSICHAR* Text = reinterpret_cast<const ANSICHAR*>(R.Data.GetData() + F.Offset);
		int32 Length = 0;
		while (Length < F.Size && Text[Length]) ++Length;
		return FString(Length, Text);
	};
	for (int32 Index = FMath::Max(FirstField, 0); Index < FMath::Min(EndField, R.Fields.Num()); ++Index)
	{
		const FRecordData::FField& F = R.Fields[Index];
		if (F.Tag == Ctda && F.Size >= 32)
		{
			const uint8* B = R.Data.GetData() + F.Offset;
			FCondition& C = Out.AddDefaulted_GetRef();
			C.Flags = B[0] & 0x1F;
			const uint8 Compare = B[0] >> 5;
			C.Compare = Compare <= 5 ? FCondition::ECompare(Compare) : FCondition::ECompare::Equal;
			uint32 ValueBits = 0;
			FMemory::Memcpy(&ValueBits, B + 4, 4);
			if (C.UsesGlobal()) C.Global = R.ResolveFormId(ValueBits);
			else FMemory::Memcpy(&C.Value, B + 4, 4);
			FMemory::Memcpy(&C.Function, B + 8, 2);
			FMemory::Memcpy(&C.Param1, B + 12, 4);
			FMemory::Memcpy(&C.Param2, B + 16, 4);
			if (C.Param1) C.Param1Form = R.ResolveFormId(C.Param1);
			if (C.Param2) C.Param2Form = R.ResolveFormId(C.Param2);
			FMemory::Memcpy(&C.RunOn, B + 20, 4);
			uint32 Reference = 0;
			FMemory::Memcpy(&Reference, B + 24, 4);
			if (C.RunOn == 2 && Reference) C.Reference = R.ResolveFormId(Reference);
			FMemory::Memcpy(&C.Param3, B + 28, 4);
		}
		else if (F.Tag == Cis1 && Out.Num()) Out.Last().StringParam1 = String(F);
		else if (F.Tag == Cis2 && Out.Num()) Out.Last().StringParam2 = String(F);
	}
}

bool CEData::EvaluateConditions(TConstArrayView<FCondition> Conditions, TFunctionRef<float(const FCondition&)> Value,
	TFunctionRef<float(const FFormKey&)> Global)
{
	// Runs of OR'd conditions form groups (the one after an OR belongs to its group); every group must hold.
	bool bAll = true, bGroup = false, bInGroup = false;
	for (const FCondition& C : Conditions)
	{
		const bool bHolds = C.Test(Value(C), C.UsesGlobal() ? Global(C.Global) : C.Value);
		bGroup = bGroup || bHolds;
		bInGroup = true;
		if (!C.IsOr())
		{
			bAll = bAll && bGroup;
			bGroup = bInGroup = false;
		}
	}
	if (bInGroup) bAll = bAll && bGroup;
	return bAll;
}
