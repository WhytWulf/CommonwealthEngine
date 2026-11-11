# Builds the editor target. Usage: powershell -ExecutionPolicy Bypass -File Scripts\Build.ps1
$ErrorActionPreference = 'Stop'
$Engine = 'C:\Program Files\Epic Games\UE_5.8'
$Project = Join-Path $PSScriptRoot '..\CommonwealthEngine.uproject' | Resolve-Path
& "$Engine\Engine\Build\BatchFiles\Build.bat" CommonwealthEngineEditor Win64 Development "-Project=$Project" -WaitMutex -NoHotReloadFromIDE
exit $LASTEXITCODE
