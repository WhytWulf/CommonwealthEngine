// SPDX-License-Identifier: MIT
#include "CEWarmFoliageCommandlet.h"
#include "CEWorld/CEWorldLog.h"
#include "AssetCompilingManager.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Engine/SkeletalMesh.h"
#include "ShaderCompiler.h"

int32 UCEWarmFoliageCommandlet::Main(const FString& Params)
{
	IAssetRegistry& Registry = IAssetRegistry::GetChecked();
	Registry.SearchAllAssets(true);
	TArray<FAssetData> Assets;
	Registry.GetAssetsByClass(USkeletalMesh::StaticClass()->GetClassPathName(), Assets, true);
	int32 Loaded = 0;
	for (const FAssetData& Asset : Assets)
	{
		const FString Path = Asset.PackagePath.ToString().ToLower();
		if (!Path.Contains(TEXT("megaplant")) && !Path.Contains(TEXT("/proceduralvegetationeditor/sampleassets/startercontent"))) continue;
		// Each species with its parts (the branches, twigs and leaves it's assembled from), materials and textures.
		if (Asset.GetAsset())
		{
			++Loaded;
			// A few at a time: the builds take a lot of memory.
			if (Loaded % 8 == 0)
			{
				FAssetCompilingManager::Get().FinishAllCompilation();
				UE_LOG(LogCEWorld, Display, TEXT("Warm foliage: %d built"), Loaded);
				CollectGarbage(RF_NoFlags);
			}
		}
	}
	FAssetCompilingManager::Get().FinishAllCompilation();
	if (GShaderCompilingManager) GShaderCompilingManager->FinishAllCompilation();
	UE_LOG(LogCEWorld, Display, TEXT("Warm foliage: %d skeletal meshes built"), Loaded);
	return 0;
}
