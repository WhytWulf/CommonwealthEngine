# SPDX-License-Identifier: MIT
# Regenerates the Niagara effects in Plugins/CEWorld/Content/Effects (after CreateMaterials, whose fire materials they use).
param([string]$Engine = 'C:\Program Files\Epic Games\UE_5.8')
$Root = Split-Path -Parent $PSScriptRoot
$Project = Join-Path $Root 'CommonwealthEngine.uproject'
& (Join-Path $Engine 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe') $Project -run=CECreateEffects -unattended -nopause -nosplash -stdout -FullStdOutLogOutput
exit $LASTEXITCODE
