// SPDX-License-Identifier: MIT
using UnrealBuildTool;

public class CEScript : ModuleRules
{
	public CEScript(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CEData" });
	}
}
