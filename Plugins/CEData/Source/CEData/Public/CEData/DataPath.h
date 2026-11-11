// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

CEDATA_API DECLARE_LOG_CATEGORY_EXTERN(LogCEData, Log, All);

namespace CEData
{
	/**
	 * Normalises a game data path so that lookups match regardless of how a
	 * plugin or archive spelled it: lower case, forward slashes, no leading
	 * slashes and no leading "data/" prefix.
	 * Example: "Data\\Textures\\Foo.DDS" -> "textures/foo.dds"
	 */
	CEDATA_API FString NormalizeDataPath(FStringView Path);
}
