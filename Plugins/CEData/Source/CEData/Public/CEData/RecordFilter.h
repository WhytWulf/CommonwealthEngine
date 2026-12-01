// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

class FFormDatabase;
struct FRecordData;

/** Something that changes records as they are read from their plugins (config-driven record patchers and distributors).
 *  Must be thread-safe: records are read from many threads. */
class CEDATA_API IRecordFilter
{
public:
	virtual ~IRecordFilter() = default;
	virtual void Apply(const FFormDatabase& Database, FRecordData& Record) const = 0;
};
