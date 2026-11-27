# Builds the editor target (or -Target CommonwealthEngine: the standalone game).
# Usage: powershell -ExecutionPolicy Bypass -File Scripts\Build.ps1 [-Target CommonwealthEngine] [-Configuration Shipping]
param([string]$Target = 'CommonwealthEngineEditor', [string]$Configuration = 'Development')
$ErrorActionPreference = 'Stop'
$Engine = 'C:\Program Files\Epic Games\UE_5.8'
$Project = Join-Path $PSScriptRoot '..\CommonwealthEngine.uproject' | Resolve-Path
& "$Engine\Engine\Build\BatchFiles\Build.bat" $Target Win64 $Configuration "-Project=$Project" -WaitMutex -NoHotReloadFromIDE
exit $LASTEXITCODE
