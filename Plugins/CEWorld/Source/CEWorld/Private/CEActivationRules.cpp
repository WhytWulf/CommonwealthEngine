// SPDX-License-Identifier: MIT
#include "CEWorld/CEActivationRules.h"

#include "CEData/PluginHeader.h"

namespace CEActivation
{
	bool IsPickupType(uint32 BaseType)
	{
		using CEData::MakeTag;
		static const uint32 Types[] = { MakeTag("MISC"), MakeTag("WEAP"), MakeTag("ARMO"), MakeTag("AMMO"), MakeTag("ALCH"), MakeTag("BOOK"),
			MakeTag("KEYM"), MakeTag("NOTE"), MakeTag("INGR") };
		for (const uint32 T : Types) if (T == BaseType) return true;
		return false;
	}

	bool IsDirectlyUsable(uint32 BaseType, bool bScripted)
	{
		using CEData::MakeTag;
		if (BaseType == 0) return false;
		if (IsPickupType(BaseType)) return true;
		if (BaseType == MakeTag("CONT") || BaseType == MakeTag("TERM") || BaseType == MakeTag("FURN") || BaseType == MakeTag("DOOR")) return true;
		return BaseType == MakeTag("ACTI") && bScripted;
	}

	bool MayGuessOver(uint32 DirectType, bool bDirectScripted, uint32 GuessType)
	{
		(void)GuessType; // (every kind of guess yields alike: the crosshair is on what's used)
		return !IsDirectlyUsable(DirectType, bDirectScripted);
	}
}
