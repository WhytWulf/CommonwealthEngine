// SPDX-License-Identifier: MIT
using UnrealBuildTool;

public class CommonwealthEngine : ModuleRules
{
	public CommonwealthEngine(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "CEData", "CESim", "CEWorld", "CEScript", "CEUI", "ProceduralMeshComponent" });
		PrivateDependencyModuleNames.AddRange(new string[] { "RHI", "InputCore", "Slate", "SlateCore", "UMG", "ApplicationCore", "AudioMixer", "NetCore", "Niagara", "Json" });
	}
}
