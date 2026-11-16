// SPDX-License-Identifier: MIT
using UnrealBuildTool;

/** Editor-only tools that build the engine's own assets (Niagara effects) from code. */
public class CEWorldEditor : ModuleRules
{
	public CEWorldEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PrivateDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "UnrealEd", "Niagara", "NiagaraCore", "AssetRegistry" });
	}
}
