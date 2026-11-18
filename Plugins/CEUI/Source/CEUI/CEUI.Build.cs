// SPDX-License-Identifier: MIT
using UnrealBuildTool;

public class CEUI : ModuleRules
{
	public CEUI(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "Slate", "SlateCore" });
		PrivateDependencyModuleNames.AddRange(new string[] { "ImageWrapper", "BinkMediaPlayer" });
	}
}
