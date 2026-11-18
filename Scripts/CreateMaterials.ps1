# SPDX-License-Identifier: MIT
# Regenerates the base materials in Plugins/CEWorld/Content/Materials (-Only M_CE_Membrane,M_CE_Fog: just those).
param([string]$Engine = 'C:\Program Files\Epic Games\UE_5.8', [string]$Only = '')
$env:CE_MATERIALS = $Only
$Root = Split-Path -Parent $PSScriptRoot
$Project = Join-Path $Root 'CommonwealthEngine.uproject'
$Script = Join-Path $PSScriptRoot 'CreateMaterials.py'
& (Join-Path $Engine 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe') $Project -run=pythonscript "-script=$Script" -unattended -nopause -nosplash -stdout -FullStdOutLogOutput
exit $LASTEXITCODE
