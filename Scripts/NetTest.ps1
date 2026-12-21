# Two-process network smoke test: a headless listen server (with the host's own
# player) and a headless remote client on localhost.
# Usage: powershell -ExecutionPolicy Bypass -File Scripts\NetTest.ps1 [-Scenario basic|reject|door|sneak|prop|sync|weather|roam|areas|build]
# 'door' needs the real game data (TestData config): both sides load Vault111Cryo and the host opens a door.
param([ValidateSet('basic', 'reject', 'door', 'sneak', 'prop', 'sync', 'weather', 'roam', 'areas', 'build')][string]$Scenario = 'basic', [int]$Port = 17777)
$ErrorActionPreference = 'Stop'
$Engine = 'C:\Program Files\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor-Cmd.exe'
$Project = (Join-Path $PSScriptRoot '..\CommonwealthEngine.uproject' | Resolve-Path).Path
$LogDir = Join-Path (Split-Path $Project) 'Saved\NetTest'
New-Item -ItemType Directory -Force $LogDir | Out-Null
$ServerLog = Join-Path $LogDir "server-$Scenario.log"
$ClientLog = Join-Path $LogDir "client-$Scenario.log"
Remove-Item $ServerLog, $ClientLog -ErrorAction SilentlyContinue

$ClientWaitMs = 150000
$Common = @('-game', '-nullrhi', '-nosound', '-unattended', '-nopause', '-nosplash', '-dpcvars=ce.Save.Autosave=0')
if ($Scenario -eq 'basic') {
    $ServerArgs = @("`"$Project`"", "/Engine/Maps/Entry?listen", "-port=$Port", '-CENetTest=server', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ServerLog`""
    $ClientArgs = @("`"$Project`"", "127.0.0.1:$Port", '-CENetTest=client', '-CEPlayerName=Friend', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ClientLog`""
    $ClientMarker = 'CE_NETTEST_CLIENT_PASS'
    $ServerMarker = 'CE_NETTEST_SERVER_PASS'
} elseif ($Scenario -eq 'sneak') {
    # The host sneaks unnoticed, is noticed, then takes the Pip-Boy; the client watches its body.
    $ServerArgs = @("`"$Project`"", "/Engine/Maps/Entry?listen", "-port=$Port", '-CENetTest=server_sneak', '-CECell=Vault111Cryo', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ServerLog`""
    $ClientArgs = @("`"$Project`"", "127.0.0.1:$Port", '-CENetTest=client_sneak', '-CEPlayerName=Friend', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ClientLog`""
    $ClientMarker = 'CE_NETTEST_CLIENT_PASS'
    $ServerMarker = 'CE_NETTEST_SERVER_PASS'
} elseif ($Scenario -eq 'prop') {
    # The host breaks a vault chair after the client joins; the client sees it in pieces.
    $ServerArgs = @("`"$Project`"", "/Engine/Maps/Entry?listen", "-port=$Port", '-CENetTest=server_prop', '-CECell=Vault111Cryo', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ServerLog`""
    $ClientArgs = @("`"$Project`"", "127.0.0.1:$Port", '-CENetTest=client_prop', '-CEPlayerName=Friend', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ClientLog`""
    $ClientMarker = 'CE_NETTEST_CLIENT_PASS'
    $ServerMarker = 'CE_NETTEST_SERVER_PASS'
} elseif ($Scenario -eq 'sync') {
    # The host's script state (item mods, screen effects, fires, activation blocks) reaches a client, set before and after it joins.
    $ServerArgs = @("`"$Project`"", "/Engine/Maps/Entry?listen", "-port=$Port", '-CENetTest=server_sync', '-CECell=Vault111Cryo', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ServerLog`""
    $ClientArgs = @("`"$Project`"", "127.0.0.1:$Port", '-CENetTest=client_sync', '-CEPlayerName=Friend', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ClientLog`""
    $ClientMarker = 'CE_NETTEST_CLIENT_PASS'
    $ServerMarker = 'CE_NETTEST_SERVER_PASS'
} elseif ($Scenario -eq 'weather') {
    # Outdoors: snow and wet lying on the host (before the client joins) lie on the client too.
    # (A 3x3 grid each, no distant LOD: two full exteriors at once ran the machine out of memory.)
    $Common = $Common | ForEach-Object { if ($_ -like '-dpcvars=*') { $_ + ',ce.Exterior.Radius=1,ce.Lod=0' } else { $_ } }
    $ClientWaitMs = 480000 # (outdoors takes the client minutes to load)
    $ServerArgs = @("`"$Project`"", "/Engine/Maps/Entry?listen", "-port=$Port", '-CENetTest=server_weather', '-CEWorldSpace=Commonwealth', '-CEGrid=-19,22', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ServerLog`""
    $ClientArgs = @("`"$Project`"", "127.0.0.1:$Port", '-CENetTest=client_weather', '-CEPlayerName=Friend', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ClientLog`""
    $ClientMarker = 'CE_NETTEST_CLIENT_PASS'
    $ServerMarker = 'CE_NETTEST_SERVER_PASS'
} elseif ($Scenario -eq 'roam') {
    # Outdoors: the host moves the friend three cells away (beyond its own 3x3 grid); it must load the ground there too.
    # (No distant LOD: two outdoor instances with it ran Windows out of paging file.)
    $Common = $Common | ForEach-Object { if ($_ -like '-dpcvars=*') { $_ + ',ce.Exterior.Radius=1,ce.Exterior.FriendRadius=1,ce.Lod=0' } else { $_ } }
    $ClientWaitMs = 690000
    $ServerArgs = @("`"$Project`"", "/Engine/Maps/Entry?listen", "-port=$Port", '-CENetTest=server_roam', '-CEWorldSpace=Commonwealth', '-CEGrid=-19,22', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ServerLog`""
    $ClientArgs = @("`"$Project`"", "127.0.0.1:$Port", '-CENetTest=client_roam', '-CEPlayerName=Friend', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ClientLog`""
    $ClientMarker = 'CE_NETTEST_CLIENT_PASS'
    $ServerMarker = 'CE_NETTEST_SERVER_PASS'
} elseif ($Scenario -eq 'areas') {
    # Separate areas: the host stays in the vault while the friend is sent alone to another interior; the host joins
    # them there, then the friend goes outside alone. (No distant LOD, as for roam.)
    $Common = $Common | ForEach-Object { if ($_ -like '-dpcvars=*') { $_ + ',ce.Exterior.Radius=1,ce.Lod=0' } else { $_ } }
    $ClientWaitMs = 690000
    $ServerArgs = @("`"$Project`"", "/Engine/Maps/Entry?listen", "-port=$Port", '-CENetTest=server_areas', '-CECell=Vault111Cryo', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ServerLog`""
    $ClientArgs = @("`"$Project`"", "127.0.0.1:$Port", '-CENetTest=client_areas', '-CEPlayerName=Friend', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ClientLog`""
    $ClientMarker = 'CE_NETTEST_CLIENT_PASS'
    $ServerMarker = 'CE_NETTEST_SERVER_PASS'
} elseif ($Scenario -eq 'build') {
    # Settlement building in a slot of its own: the friend goes outside alone (the host stays in the vault) and builds
    # by the nearest settlement's workbench, free. (No distant LOD, as for roam.)
    $Common = $Common | ForEach-Object { if ($_ -like '-dpcvars=*') { $_ + ',ce.Exterior.Radius=1,ce.Lod=0,ce.Workshop.Free=1' } else { $_ } }
    $ClientWaitMs = 690000
    $ServerArgs = @("`"$Project`"", "/Engine/Maps/Entry?listen", "-port=$Port", '-CENetTest=server_build', '-CECell=Vault111Cryo', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ServerLog`""
    $ClientArgs = @("`"$Project`"", "127.0.0.1:$Port", '-CENetTest=client_build', '-CEPlayerName=Friend', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ClientLog`""
    $ClientMarker = 'CE_NETTEST_CLIENT_PASS'
    $ServerMarker = 'CE_NETTEST_SERVER_PASS'
} elseif ($Scenario -eq 'door') {
    $ServerArgs = @("`"$Project`"", "/Engine/Maps/Entry?listen", "-port=$Port", '-CENetTest=server_door', '-CECell=Vault111Cryo', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ServerLog`""
    $ClientArgs = @("`"$Project`"", "127.0.0.1:$Port", '-CENetTest=client_door', '-CEPlayerName=Friend', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ClientLog`""
    $ClientMarker = 'CE_NETTEST_CLIENT_PASS'
    $ServerMarker = 'CE_NETTEST_SERVER_PASS'
} else {
    $ServerArgs = @("`"$Project`"", "/Engine/Maps/Entry?listen", "-port=$Port", '-CENetTest=server_reject', '-CESharedMods=Shared.esm:42') + $Common + "-abslog=`"$ServerLog`""
    $ClientArgs = @("`"$Project`"", "127.0.0.1:$Port", '-CENetTest=client_reject', '-CEPlayerName=Outdated', '-CESharedMods=Shared.esm:41') + $Common + "-abslog=`"$ClientLog`""
    $ClientMarker = 'CE_NETTEST_REJECT_PASS'
    $ServerMarker = 'CE_NETTEST_SERVER_PASS'
}

$Server = Start-Process -FilePath $Engine -ArgumentList $ServerArgs -PassThru -WindowStyle Hidden
# Give the listen server time to start before the client connects.
$Deadline = (Get-Date).AddSeconds(120)
while (-not ((Test-Path $ServerLog) -and (Select-String -Path $ServerLog -Pattern 'Session server started' -Quiet))) {
    if ((Get-Date) -gt $Deadline -or $Server.HasExited) { break }
    Start-Sleep -Milliseconds 500
}
Start-Sleep -Seconds 3
$Client = Start-Process -FilePath $Engine -ArgumentList $ClientArgs -PassThru -WindowStyle Hidden

$null = $Client.WaitForExit($ClientWaitMs)
$null = $Server.WaitForExit(30000)
foreach ($P in @($Client, $Server)) { if (-not $P.HasExited) { Stop-Process -Id $P.Id -Force } }

$ClientOk = (Test-Path $ClientLog) -and (Select-String -Path $ClientLog -Pattern $ClientMarker -Quiet)
$ServerOk = (Test-Path $ServerLog) -and (Select-String -Path $ServerLog -Pattern $ServerMarker -Quiet)
Write-Host "--- server ($ServerLog)"
if (Test-Path $ServerLog) { Select-String -Path $ServerLog -Pattern 'CE_NETTEST|LogCESim|LogCommonwealth|LogNet: (Error|Warning)|Listen' | Select-Object -Last 15 | ForEach-Object { $_.Line } }
Write-Host "--- client ($ClientLog)"
if (Test-Path $ClientLog) { Select-String -Path $ClientLog -Pattern 'CE_NETTEST|LogCESim|LogCommonwealth|LogNet: (Error|Warning)|Browse' | Select-Object -Last 15 | ForEach-Object { $_.Line } }
if ($ClientOk -and $ServerOk) { Write-Host "NETTEST $Scenario PASSED"; exit 0 } else { Write-Host "NETTEST $Scenario FAILED (client=$ClientOk server=$ServerOk)"; exit 1 }
