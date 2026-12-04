// SPDX-License-Identifier: MIT
#pragma once

#include "Commandlets/Commandlet.h"
#include "CEWarmFoliageCommandlet.generated.h"

/**
 * -run=CEWarmFoliage: loads every foliage species (Megaplants, the Procedural Vegetation Editor's plants) and waits
 * for Unreal to build them (Nanite, skinning, textures, shaders) into the derived data cache, once, so the game never
 * builds them while a cell loads (it would stall for minutes, and a branch mesh's build once hung it).
 */
UCLASS()
class UCEWarmFoliageCommandlet : public UCommandlet
{
	GENERATED_BODY()
public:
	virtual int32 Main(const FString& Params) override;
};
