#requires -Version 5
<#
Two-player headless regression test for DeathmatchParty (mid-game join crash).

Launches a listen server, waits until the match is InProgress, joins a second
client MID-GAME, then keeps both running until the match reaches Cooldown.
This exercises the ClientJoinMidgame -> HandleMatchHasStarted / SetAnnouncementCountdown
paths where a joiner has no WarmupWidget. Uses the IP net driver + Null OSS so it
does not depend on Steam.

The server match duration is overridden to -MatchTimeSec (default 25) via the
test-only CVar dp.Test.MatchTimeOverride, so a full run finishes in ~1 minute
instead of waiting out the BP match (~150 s). Do not set it below ~20 s: the
headless client needs ~18 s to join, and the join MUST land during InProgress
to exercise the reported crash path. The harness enforces this and FAILS if the
joiner arrives after the server has already reached Cooldown.

Asserts (exit 1 if any fails):
  - server applied the match time override (log line present)
  - server reaches InProgress BEFORE the client joins
  - joiner arrives during InProgress (server not yet in Cooldown at join)
  - server logs "Join succeeded"
  - client loads the target map
  - server reaches Cooldown (joiner survives the cooldown countdown)
  - both processes are still alive at the end (joiner survived Cooldown ticks)
  - joiner CPU time grows during Cooldown (process CPU-active; a spin would also
    grow CPU, so this is liveness evidence, not proof of healthy ticks)
On any FAIL the current logs are preserved as twoplayer_*_fail.log in the temp dir.
  - no crash / ensure / unhandled exception in either log
  - zero "Error:" lines in either log
-FORCELOGFLUSH keeps both logs flushed so a force-stop cannot lose the tail.

Usage:
  powershell -ExecutionPolicy Bypass -File Tools\TwoPlayerTest.ps1
  powershell -ExecutionPolicy Bypass -File Tools\TwoPlayerTest.ps1 -Map /Game/Assets/Maps/PartyMap
  powershell -ExecutionPolicy Bypass -File Tools\TwoPlayerTest.ps1 -MatchTimeSec 30
Logs: %LOCALAPPDATA%\Temp\opencode\twoplayer_server.log / twoplayer_client.log
#>
param(
	[string]$Map = "/Game/Assets/Maps/PickUpGym",
	[int]$Port = 7777,
	[int]$MatchTimeSec = 25,
	[int]$CooldownTimeoutSec = 0
)

# Auto-scale the Cooldown wait to the overridden match length unless set explicitly.
if ($CooldownTimeoutSec -le 0) { $CooldownTimeoutSec = $MatchTimeSec + 45 }

$ErrorActionPreference = "Stop"
$UE   = "C:\Program Files\Epic Games\UE_5.7\Engine\Binaries\Win64\UnrealEditor-Cmd.exe"
$Proj = "D:\Game Dev\partydeathmatch\DeathmatchParty.uproject"
$Tmp  = Join-Path $env:LOCALAPPDATA "Temp\opencode"
New-Item -ItemType Directory -Force -Path $Tmp | Out-Null
$ServerLog = Join-Path $Tmp "twoplayer_server.log"
$ClientLog = Join-Path $Tmp "twoplayer_client.log"
Remove-Item $ServerLog,$ClientLog -ErrorAction SilentlyContinue

# Fail fast if the port is already taken (e.g. a running PIE listen server). Never kill user processes.
if (Get-NetTCPConnection -LocalPort $Port -State Listen -ErrorAction SilentlyContinue) {
	Write-Host "RESULT: FAIL - port $Port already in use; stop the other listener first." -ForegroundColor Red
	exit 1
}

$NetOverride = "-ini:Engine:[/Script/Engine.Engine]:GameNetDriverDefinitions=(DefName=GameNetDriver,DriverClassName=OnlineSubsystemUtils.IpNetDriver,DriverClassNameFallback=OnlineSubsystemUtils.IpNetDriver)"
$OssOverride = "-ini:Engine:[OnlineSubsystem]:DefaultPlatformService=Null"

function Wait-LogPattern($path, $pattern, $timeoutSec) {
	$deadline = (Get-Date).AddSeconds($timeoutSec)
	while ((Get-Date) -lt $deadline) {
		if ((Test-Path $path) -and (Select-String -Path $path -Pattern $pattern -Quiet -ErrorAction SilentlyContinue)) { return $true }
		Start-Sleep -Milliseconds 500
	}
	return $false
}
function Scan-Log($path, $pattern) {
	if (Test-Path $path) { return Select-String -Path $path -Pattern $pattern -ErrorAction SilentlyContinue }
	return $null
}
function Preserve-FailLogs {
	Copy-Item $ServerLog (Join-Path $Tmp "twoplayer_server_fail.log") -Force -ErrorAction SilentlyContinue
	Copy-Item $ClientLog (Join-Path $Tmp "twoplayer_client_fail.log") -Force -ErrorAction SilentlyContinue
}

Write-Host "[1/5] Starting listen server on $Map (port $Port)..."
$serverArgString = "`"$Proj`" `"$Map`?listen`" -game -unattended -nopause -nosplash -log -FORCELOGFLUSH `"-abslog=$ServerLog`" -port=$Port `"$NetOverride`" `"$OssOverride`" `"-dpcvars=dp.Test.MatchTimeOverride=$MatchTimeSec`""
$server = Start-Process -FilePath $UE -ArgumentList $serverArgString -PassThru -WindowStyle Hidden

Write-Host "[2/5] Waiting for server match to reach InProgress..."
$inProgress = Wait-LogPattern $ServerLog "Match State Changed from WaitingToStart to InProgress" 45
if (-not $inProgress) {
	Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue
	Preserve-FailLogs
	Write-Host "RESULT: FAIL - server never reached InProgress." -ForegroundColor Red
	exit 1
}
$overrideApplied = Scan-Log $ServerLog "Test match time override active"
if (-not $overrideApplied) {
	Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue
	Preserve-FailLogs
	Write-Host "RESULT: FAIL - match time override was not applied (dp.Test.MatchTimeOverride)." -ForegroundColor Red
	exit 1
}
Write-Host "      Match time override applied: ${MatchTimeSec}s."

Write-Host "[3/5] Joining client mid-game (127.0.0.1:$Port)..."
$clientArgString = "`"$Proj`" `"127.0.0.1:$Port`" -game -unattended -nopause -nosplash -log -FORCELOGFLUSH `"-abslog=$ClientLog`" `"$NetOverride`" `"$OssOverride`""
$client = Start-Process -FilePath $UE -ArgumentList $clientArgString -PassThru -WindowStyle Hidden

$joined   = Wait-LogPattern $ServerLog "Join succeeded" 40
$mapName  = ($Map -split "/")[-1]
$clientIn = Wait-LogPattern $ClientLog "Bringing World .*$mapName" 40
if (-not $joined -or -not $clientIn) {
	Stop-Process -Id $client.Id -Force -ErrorAction SilentlyContinue
	Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue
	Preserve-FailLogs
	Write-Host "RESULT: FAIL - client did not join mid-game (joined=$joined clientMap=$clientIn)." -ForegroundColor Red
	exit 1
}
# The join MUST land during InProgress to exercise the Q-001 crash path
# (ClientJoinMidgame -> HandleMatchHasStarted). If the server already reached
# Cooldown by the time the joiner arrived, the tuned match length was too short
# (or join latency too high) and the regression coverage is lost. Fail loudly
# rather than passing on a Cooldown join.
$joinedTooLate = Scan-Log $ServerLog "Match State Changed from InProgress to Cooldown"
if ($joinedTooLate) {
	Stop-Process -Id $client.Id -Force -ErrorAction SilentlyContinue
	Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue
	Preserve-FailLogs
	Write-Host "RESULT: FAIL - joiner arrived after Cooldown; mid-game join coverage lost (raise -MatchTimeSec)." -ForegroundColor Red
	exit 1
}
Write-Host "      Client joined mid-game during InProgress and loaded $mapName."

Write-Host "[4/5] Waiting for server to reach Cooldown (up to $CooldownTimeoutSec s)..."
$deadline = (Get-Date).AddSeconds($CooldownTimeoutSec)
$cooldown = $false
$diedEarly = $false
while ((Get-Date) -lt $deadline) {
	if ((Test-Path $ServerLog) -and (Select-String -Path $ServerLog -Pattern "Match State Changed from InProgress to Cooldown" -Quiet -ErrorAction SilentlyContinue)) { $cooldown = $true; break }
	if ($client.HasExited -or $server.HasExited) { $diedEarly = $true; break }
	Start-Sleep -Milliseconds 500
}
$clientCpuActive = $false
if ($cooldown) {
	# Let the joiner run through a few cooldown countdown seconds.
	# CPU-time growth shows the process is CPU-active (a quiet log does not);
	# it cannot distinguish healthy ticks from a busy spin.
	$cpuBefore = (Get-Process -Id $client.Id -ErrorAction SilentlyContinue).CPU
	Start-Sleep -Seconds 6
	$cpuAfter = (Get-Process -Id $client.Id -ErrorAction SilentlyContinue).CPU
	$clientCpuActive = ($null -ne $cpuBefore) -and ($null -ne $cpuAfter) -and ($cpuAfter -gt $cpuBefore)
	Write-Host ("      Joiner CPU time during Cooldown: {0:N2}s -> {1:N2}s (cpuActive={2})" -f $cpuBefore, $cpuAfter, $clientCpuActive)
}

Write-Host "[5/5] Stopping both processes and scanning logs..."
$clientAlive = -not $client.HasExited
$serverAlive = -not $server.HasExited
Stop-Process -Id $client.Id -Force -ErrorAction SilentlyContinue
Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue
Start-Sleep -Seconds 2

$CrashPattern = "EXCEPTION_ACCESS_VIOLATION|Unhandled Exception|Fatal error|Assertion failed|Ensure condition failed|=== Critical error"
$serverCrash = Scan-Log $ServerLog $CrashPattern
$clientCrash = Scan-Log $ClientLog $CrashPattern
$serverErr = Scan-Log $ServerLog "Error:"
$clientErr = Scan-Log $ClientLog "Error:"

# Preserve evidence before any FAIL branch can be followed by a cleanup/re-run.
$failed = ($serverCrash -or $clientCrash -or -not $cooldown -or $diedEarly -or -not $clientAlive -or -not $serverAlive -or -not $clientCpuActive -or $serverErr -or $clientErr)
if ($failed) { Preserve-FailLogs }

Write-Host "`n----- Server milestones -----"
Scan-Log $ServerLog "IpNetDriver listening|Bringing World|Match State Changed|Join succeeded|Test match time override" | ForEach-Object { $_.Line }
Write-Host "`n----- Client milestones -----"
Scan-Log $ClientLog "Bringing World|Match State Changed|Join" | ForEach-Object { $_.Line }
Write-Host "`n----- Error: lines (review) -----"
if ($serverErr) { Write-Host "Server:"; $serverErr | ForEach-Object { $_.Line } }
if ($clientErr) { Write-Host "Client:"; $clientErr | ForEach-Object { $_.Line } }
if (-not $serverErr -and -not $clientErr) { Write-Host "(none)" }

if ($serverCrash -or $clientCrash) {
	Write-Host "`nRESULT: FAIL - crash/ensure detected." -ForegroundColor Red
	if ($serverCrash) { Write-Host "Server:"; $serverCrash | ForEach-Object { $_.Line } }
	if ($clientCrash) { Write-Host "Client:"; $clientCrash | ForEach-Object { $_.Line } }
	exit 1
}
if (-not $cooldown) {
	Write-Host "`nRESULT: FAIL - server never reached Cooldown within timeout." -ForegroundColor Red
	exit 1
}
if ($diedEarly -or -not $clientAlive -or -not $serverAlive) {
	Write-Host "`nRESULT: FAIL - a process exited before the end (clientAlive=$clientAlive serverAlive=$serverAlive diedEarly=$diedEarly)." -ForegroundColor Red
	exit 1
}
if (-not $clientCpuActive) {
	Write-Host "`nRESULT: FAIL - joiner process was not CPU-active during Cooldown." -ForegroundColor Red
	exit 1
}
if ($serverErr -or $clientErr) {
	Write-Host "`nRESULT: FAIL - Error: lines present in logs (see above)." -ForegroundColor Red
	exit 1
}
Write-Host "`nRESULT: PASS - mid-game join + InProgress + Cooldown completed, both alive, no crash/ensure/errors." -ForegroundColor Green
exit 0
