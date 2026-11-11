# Runs automation tests headless. Usage: powershell -ExecutionPolicy Bypass -File Scripts\RunTests.ps1 [-Filter CommonwealthEngine]
param([string]$Filter = 'CommonwealthEngine')
$ErrorActionPreference = 'Stop'
$Engine = 'C:\Program Files\Epic Games\UE_5.8'
$Project = Join-Path $PSScriptRoot '..\CommonwealthEngine.uproject' | Resolve-Path
& "$Engine\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" $Project "-ExecCmds=Automation RunTests $Filter;Quit" `
  -unattended -nopause -nullrhi -nosplash -nosound -stdout -FullStdOutLogOutput -TestExit='Automation Test Queue Empty' |
  Select-String -Pattern 'Test Completed|Result=\{Fail|LogAutomationController: .*\.ba2:|Error:'
exit $LASTEXITCODE
