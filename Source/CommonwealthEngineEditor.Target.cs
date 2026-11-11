// SPDX-License-Identifier: MIT
using UnrealBuildTool;

public class CommonwealthEngineEditorTarget : TargetRules
{
	public CommonwealthEngineEditorTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Editor;
		DefaultBuildSettings = BuildSettingsVersion.Latest;
		IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
		ExtraModuleNames.Add("CommonwealthEngine");
	}
}
