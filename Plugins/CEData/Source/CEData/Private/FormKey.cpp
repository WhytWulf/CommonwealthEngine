// SPDX-License-Identifier: MIT
#include "CEData/FormKey.h"

FString FFormKey::ToString() const
{
	return IsNull() ? FString(TEXT("None")) : FString::Printf(TEXT("%s:%06X"), *Plugin.ToString(), LocalId);
}

FFormKey CEData::ResolveFileFormId(uint32 FileFormId, FName Self, TConstArrayView<FName> Masters)
{
	if (FileFormId == 0)
	{
		return FFormKey();
	}
	const uint32 MasterIndex = FileFormId >> 24;
	const FName Owner = MasterIndex < uint32(Masters.Num()) ? Masters[MasterIndex] : Self;
	return FFormKey(Owner, FileFormId);
}
