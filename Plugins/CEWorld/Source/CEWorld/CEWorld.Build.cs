// SPDX-License-Identifier: MIT
using UnrealBuildTool;

public class CEWorld : ModuleRules
{
	public CEWorld(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "CEData", "CEScript" });
		PrivateDependencyModuleNames.AddRange(new string[] { "RenderCore", "RHI", "MeshDescription", "StaticMeshDescription", "ProceduralMeshComponent", "Niagara" });
	}
}
