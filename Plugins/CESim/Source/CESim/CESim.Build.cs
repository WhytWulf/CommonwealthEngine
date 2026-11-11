// SPDX-License-Identifier: MIT
using UnrealBuildTool;

public class CESim : ModuleRules
{
	public CESim(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CEData" });
	}
}
