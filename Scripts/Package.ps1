# Builds a standalone copy of the game (no editor needed to run it).
# Usage: powershell -ExecutionPolicy Bypass -File Scripts\Package.ps1 [-Configuration Development|Shipping] [-Out <folder>]
# The result is <Out>\Windows\CommonwealthEngine.exe. It carries no game data: on start it reads the player's own Fallout 4
# (see GameData.ini.example, copied beside the executable).
param(
	[ValidateSet('Development', 'Shipping')] [string]$Configuration = 'Development',
	[string]$Out = (Join-Path $PSScriptRoot '..\Packaged')
)
$ErrorActionPreference = 'Stop'
$Engine = 'C:\Program Files\Epic Games\UE_5.8'
$Project = Join-Path $PSScriptRoot '..\CommonwealthEngine.uproject' | Resolve-Path
New-Item -ItemType Directory -Force -Path $Out | Out-Null
$Out = Resolve-Path $Out
& "$Engine\Engine\Build\BatchFiles\RunUAT.bat" BuildCookRun "-project=$Project" -platform=Win64 "-clientconfig=$Configuration" `
	-build -cook -stage -pak -iostore -prereqs -archive "-archivedirectory=$Out" -nop4 -utf8output -unattended
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Copy-Item (Join-Path $PSScriptRoot '..\docs\GameData.ini.example') (Join-Path $Out 'Windows\GameData.ini.example') -Force
Write-Host "Packaged to $Out\Windows"
