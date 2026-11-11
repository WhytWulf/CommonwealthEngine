// SPDX-License-Identifier: MIT
using UnrealBuildTool;

public class CommonwealthEngineTarget : TargetRules
{
	public CommonwealthEngineTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Game;
		DefaultBuildSettings = BuildSettingsVersion.Latest;
		IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
		ExtraModuleNames.Add("CommonwealthEngine");
	}
}
