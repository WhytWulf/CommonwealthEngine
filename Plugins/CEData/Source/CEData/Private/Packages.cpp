// SPDX-License-Identifier: MIT
#include "CEData/Packages.h"
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"
#include "CEData/FormDatabase.h"

namespace
{
	FString FieldString(const FRecordData& R, const FRecordData::FField& F)
	{
		const ANSICHAR* Text = reinterpret_cast<const ANSICHAR*>(R.Data.GetData() + F.Offset);
		int32 Length = 0;
		while (Length < F.Size && Text[Length]) ++Length;
		return FString(Length, Text);
	}
	template <typename T> T FieldValue(const FRecordData& R, const FRecordData::FField& F, int32 At = 0)
	{
		T V{};
		if (At + int32(sizeof(T)) <= F.Size) FMemory::Memcpy(&V, R.Data.GetData() + F.Offset + At, sizeof(T));
		return V;
	}
	FString Squash(const FString& S) { return S.Replace(TEXT(" "), TEXT("")).ToLower(); }
}

const FPackageInput* FPackageInfo::FindInput(const FString& Name) const
{
	const FString Want = Squash(Name);
	for (const TPair<int32, FString>& Pair : InputNames)
	{
		if (Squash(Pair.Value) == Want)
		{
			if (const FPackageInput* Input = FindInput(Pair.Key)) return Input;
		}
	}
	return nullptr;
}

bool FPackageInfo::IsScheduled(float GameHour, int32 Weekday, int32 DayOfMonth, int32 MonthOfYear) const
{
	if (Month >= 0 && MonthOfYear >= 0 && Month != MonthOfYear) return false;
	if (DayOfWeek >= 0 && Weekday >= 0)
	{
		bool bDay = true;
		switch (DayOfWeek)
		{
		case 7: bDay = Weekday >= 1 && Weekday <= 5; break;
		case 8: bDay = Weekday == 0 || Weekday == 6; break;
		case 9: bDay = Weekday == 1 || Weekday == 3 || Weekday == 5; break;
		case 10: bDay = Weekday == 2 || Weekday == 4; break;
		default: bDay = DayOfWeek == Weekday; break;
		}
		if (!bDay) return false;
	}
	if (Date > 0 && DayOfMonth > 0 && Date != DayOfMonth) return false;
	if (Hour < 0) return true;
	const float Start = Hour + FMath::Max<int32>(Minute, 0) / 60.f;
	const float Length = DurationMinutes / 60.f;
	if (Length <= 0.f) return FMath::IsNearlyEqual(GameHour, Start, 0.5f) || (GameHour >= Start && GameHour < Start + 1.f);
	// Wraps past midnight (20:00 for 6 hours runs to 02:00).
	const float Since = FMath::Fmod(GameHour - Start + 48.f, 24.f);
	return Since < Length;
}

bool CEData::DecodePackage(const FRecordData& R, FPackageInfo& Out)
{
	if (R.Type != MakeTag("PACK")) return false;
	Out = FPackageInfo();
	Out.Form = R.Form;
	Out.EditorId = R.GetString(MakeTag("EDID"));
	Out.OwnerQuest = R.GetFormKey(MakeTag("QNAM"));
	enum class EPart { Head, Inputs, Tree, Names, OnBegin, OnEnd, OnChange } Part = EPart::Head;
	int32 NextUnam = 0;          // the k-th UNAM of the input values gives the k-th value's index
	int32 PackageConditionsFrom = -1, PackageConditionsTo = -1;
	int32 BranchConditionsFrom = -1;
	int32 NameIndex = -1;
	auto CloseBranchConditions = [&](int32 Field)
	{
		if (BranchConditionsFrom >= 0 && Out.Tree.Num()) DecodeConditions(R, BranchConditionsFrom, Field, Out.Tree.Last().Conditions);
		BranchConditionsFrom = -1;
	};
	for (int32 i = 0; i < R.Fields.Num(); ++i)
	{
		const FRecordData::FField& F = R.Fields[i];
		const uint32 Tag = F.Tag;
		if (Tag == MakeTag("PKDT"))
		{
			Out.Flags = FieldValue<uint32>(R, F);
			Out.Type = FieldValue<uint8>(R, F, 4);
			Out.Speed = FieldValue<uint8>(R, F, 6);
			Out.InterruptFlags = FieldValue<uint16>(R, F, 8);
		}
		else if (Tag == MakeTag("PSDT"))
		{
			Out.Month = FieldValue<int8>(R, F, 0);
			Out.DayOfWeek = FieldValue<int8>(R, F, 1);
			Out.Date = FieldValue<int8>(R, F, 2);
			Out.Hour = FieldValue<int8>(R, F, 3);
			Out.Minute = FieldValue<int8>(R, F, 4);
			Out.DurationMinutes = FieldValue<int32>(R, F, 8);
		}
		else if (Tag == MakeTag("CTDA") && Part == EPart::Head)
		{
			if (PackageConditionsFrom < 0) PackageConditionsFrom = i;
			PackageConditionsTo = i + 1;
		}
		else if ((Tag == MakeTag("CIS1") || Tag == MakeTag("CIS2")) && Part == EPart::Head) PackageConditionsTo = i + 1;
		else if (Tag == MakeTag("PKCU"))
		{
			const uint32 Id = FieldValue<uint32>(R, F, 4);
			if (Id) Out.Template = R.ResolveFormId(Id);
			Part = EPart::Inputs;
		}
		else if (Tag == MakeTag("XNAM")) Part = EPart::Tree;
		else if (Part == EPart::Inputs)
		{
			if (Tag == MakeTag("ANAM")) Out.Inputs.AddDefaulted_GetRef().Type = FieldString(R, F);
			else if (Tag == MakeTag("UNAM"))
			{
				if (Out.Inputs.IsValidIndex(NextUnam)) Out.Inputs[NextUnam].Index = FieldValue<int8>(R, F);
				++NextUnam;
			}
			else if (Out.Inputs.Num())
			{
				FPackageInput& In = Out.Inputs.Last();
				if (Tag == MakeTag("CNAM"))
				{
					if (F.Size == 1) In.Number = In.Integer = FieldValue<uint8>(R, F);
					else if (In.Type == TEXT("Float")) In.Number = FieldValue<float>(R, F);
					else { In.Integer = FieldValue<int32>(R, F); In.Number = float(In.Integer); }
				}
				else if (Tag == MakeTag("PLDT"))
				{
					In.Location.Type = FieldValue<int32>(R, F);
					In.Location.Value = FieldValue<uint32>(R, F, 4);
					In.Location.Radius = FieldValue<int32>(R, F, 8);
					const int32 T = In.Location.Type;
					if ((T == 0 || T == 1 || T == 4 || T == 6) && In.Location.Value) In.Location.Form = R.ResolveFormId(In.Location.Value);
				}
				else if (Tag == MakeTag("PTDA"))
				{
					In.Target.Type = FieldValue<int32>(R, F);
					In.Target.Value = FieldValue<uint32>(R, F, 4);
					In.Target.Count = FieldValue<int32>(R, F, 8);
					const int32 T = In.Target.Type;
					// A linked reference names the link's keyword (0: the unkeyworded link).
					if ((T == 0 || T == 1 || T == 3 || T == 7) && In.Target.Value) In.Target.Form = R.ResolveFormId(In.Target.Value);
				}
				else if (Tag == MakeTag("TPIC")) In.Topic = R.ResolveFormId(FieldValue<uint32>(R, F));
			}
		}
		else if (Part == EPart::Tree || Part == EPart::Names)
		{
			if (Tag == MakeTag("UNAM"))
			{
				CloseBranchConditions(i);
				Part = EPart::Names;
				NameIndex = FieldValue<int8>(R, F);
			}
			else if (Part == EPart::Names && Tag == MakeTag("BNAM")) Out.InputNames.Add(NameIndex, FieldString(R, F));
			else if (Part == EPart::Names) {}
			else if (Tag == MakeTag("ANAM"))
			{
				CloseBranchConditions(i);
				Out.Tree.AddDefaulted_GetRef().Type = FieldString(R, F);
			}
			else if (Out.Tree.Num())
			{
				FPackageBranch& B = Out.Tree.Last();
				if (Tag == MakeTag("CTDA") && BranchConditionsFrom < 0) BranchConditionsFrom = i;
				else if (Tag == MakeTag("PRCB")) { CloseBranchConditions(i); B.ChildCount = FieldValue<int32>(R, F); B.BranchFlags = FieldValue<uint32>(R, F, 4); }
				else if (Tag == MakeTag("PNAM")) { CloseBranchConditions(i); B.Procedure = FieldString(R, F); }
				else if (Tag == MakeTag("FNAM")) B.ProcedureFlags = FieldValue<uint32>(R, F);
				else if (Tag == MakeTag("PKC2")) B.Inputs.Add(FieldValue<int8>(R, F));
			}
		}
		if (Tag == MakeTag("POBA")) { CloseBranchConditions(i); Part = EPart::OnBegin; }
		else if (Tag == MakeTag("POEA")) Part = EPart::OnEnd;
		else if (Tag == MakeTag("POCA")) Part = EPart::OnChange;
		else if (Tag == MakeTag("INAM"))
		{
			const uint32 Id = FieldValue<uint32>(R, F);
			const FFormKey Idle = Id ? R.ResolveFormId(Id) : FFormKey();
			if (Part == EPart::OnBegin) Out.OnBeginIdle = Idle;
			else if (Part == EPart::OnEnd) Out.OnEndIdle = Idle;
			else if (Part == EPart::OnChange) Out.OnChangeIdle = Idle;
		}
	}
	CloseBranchConditions(R.Fields.Num());
	if (PackageConditionsFrom >= 0) DecodeConditions(R, PackageConditionsFrom, PackageConditionsTo, Out.Conditions);
	return true;
}

bool CEData::ResolvePackage(const FFormDatabase& Database, const FFormKey& Package, FPackageInfo& Out, FString* OutError)
{
	FRecordData Record;
	FString Error;
	if (!Database.Read(Package, Record, Error) || !DecodePackage(Record, Out))
	{
		if (OutError) *OutError = Error.IsEmpty() ? TEXT("not a package") : Error;
		return false;
	}
	if (Out.Template.IsNull() || Out.Template == Out.Form) return true;
	FPackageInfo Template;
	if (!Database.Read(Out.Template, Record, Error) || !DecodePackage(Record, Template))
	{
		if (OutError) *OutError = FString::Printf(TEXT("template %s: %s"), *Out.Template.ToString(), *Error);
		return false;
	}
	// The template's tree and input names; its inputs' defaults where the package sets none.
	Out.Tree = MoveTemp(Template.Tree);
	for (const TPair<int32, FString>& Name : Template.InputNames) Out.InputNames.FindOrAdd(Name.Key, Name.Value);
	for (const FPackageInput& Default : Template.Inputs)
	{
		if (!Out.FindInput(Default.Index)) Out.Inputs.Add(Default);
	}
	if (Out.OnBeginIdle.IsNull()) Out.OnBeginIdle = Template.OnBeginIdle;
	return true;
}
