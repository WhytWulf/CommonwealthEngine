// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

namespace CEWorld
{
	/**
	 * How much a local light (a lamp, a workshop light, a flashlight, a fire) scatters in the volumetric fog
	 * (ce.Sky.LocalLightsInFog; 0 by default). The game hazes only the sun's and moon's light; Unreal lets every light
	 * scatter, and with a weather's coloured, forward-scattering god rays a light seen down its beam became a big banded
	 * disc of the fog's colour. Give it to each local light's VolumetricScatteringIntensity when it's made.
	 */
	CEWORLD_API float LocalLightFogScatter();
}
