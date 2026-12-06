// SPDX-License-Identifier: MIT
using UnrealBuildTool;

public class CEWorld : ModuleRules
{
	public CEWorld(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "InputCore", "Json", "CEData", "CEScript" });
		PrivateDependencyModuleNames.AddRange(new string[] { "RenderCore", "RHI", "MeshDescription", "StaticMeshDescription", "ProceduralMeshComponent", "Niagara", "AudioMixer", "AudioExtensions", "AssetRegistry", "AnimationCore" });
		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			// The operating system's WMA decoder (Media Foundation) for the game's xWMA sound and music.
			PublicSystemLibraries.AddRange(new string[] { "mfplat.lib", "mfuuid.lib", "wmcodecdspuuid.lib", "ole32.lib" });
		}
	}
}
