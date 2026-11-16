// SPDX-License-Identifier: MIT
#pragma once

#include "Commandlets/Commandlet.h"
#include "CECreateEffectsCommandlet.generated.h"

/**
 * Builds the engine's Niagara effects (Plugins/CEWorld/Content/Effects) from Niagara's lightweight templates, set up
 * through reflection (the lightweight emitter isn't open to Python). -Dump=<system path> lists a system's emitter
 * modules and their settings instead.
 */
UCLASS()
class UCECreateEffectsCommandlet : public UCommandlet
{
	GENERATED_BODY()
public:
	virtual int32 Main(const FString& Params) override;
};
