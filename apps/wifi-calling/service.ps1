# SPDX-License-Identifier: MIT
# The Wi-Fi calling service on the phone.
#   Install: compiles Carry.cs + Names.cs + Second.cs + Service.cs (copied beside this file) with the compiler Windows brings, puts the program where only
#            administrators may write, makes the service (starts with Windows, not started now) and sets the option when there is none.
#   Remove:  stops and deletes the service, its folder and its option. Look: how it stands (states only).
param([ValidateSet('Install', 'Remove', 'Look')][string]$Act = 'Look', [ValidateRange(0, 2)][int]$Mode = 2)
$ErrorActionPreference = 'Stop'
$name = 'Op8WifiCalling'; $dir = Join-Path $env:ProgramFiles 'Op8\WifiCalling'; $exe = Join-Path $dir "$name.exe"; $key = 'HKLM:\SOFTWARE\Op8\WifiCalling'
$out = [ordered]@{ read = 1; act = $Act; error = $null }
try {
    if ($Act -ne 'Look') {
        if ($Act -eq 'Remove' -and (Get-Service $name -ErrorAction SilentlyContinue)) {
            Stop-Service $name -Force -ErrorAction SilentlyContinue
            & sc.exe delete $name | Out-Null; $out.deleted = $LASTEXITCODE
        }
    }
    if ($Act -eq 'Remove') {
        if (Test-Path -LiteralPath $exe) { Remove-Item -LiteralPath $exe -Force }
        if (Test-Path -LiteralPath $key) { Remove-Item -LiteralPath $key -Force }
    }
    if ($Act -eq 'Install') {
        New-Item -ItemType Directory -Force $dir | Out-Null
        $f = Join-Path $env:SystemRoot 'Microsoft.NET\FrameworkArm64\v4.0.30319'
        $new = Join-Path $dir 'new.exe'
        $said = & "$f\csc.exe" /nologo /utf8output /codepage:65001 /optimize+ /target:exe /platform:x64 "/out:$new" "/r:$f\System.ServiceProcess.dll" "/r:$f\System.Management.dll" "$PSScriptRoot\Carry.cs" "$PSScriptRoot\Names.cs" "$PSScriptRoot\Second.cs" "$PSScriptRoot\Service.cs"
        if ($LASTEXITCODE) { throw "compile: $(($said | select -First 4) -join ' | ')" }
        # (csc 5 cannot say ARM64: as in ../phone/build.ps1 the machine field makes Windows run it natively)
        $b = [IO.File]::ReadAllBytes($new); $o = [BitConverter]::ToInt32($b, 60) + 4
        if ([BitConverter]::ToUInt16($b, $o) -ne 0x8664) { throw 'not the x64 program expected' }
        $b[$o] = 0x64; $b[$o + 1] = 0xAA
        # (the one running is stopped only now, when there is another to take its place)
        if (Get-Service $name -ErrorAction SilentlyContinue) { Stop-Service $name -Force -ErrorAction SilentlyContinue; Start-Sleep 1 }
        [IO.File]::WriteAllBytes($exe, $b); Remove-Item -LiteralPath $new -Force
        if (-not (Get-Service $name -ErrorAction SilentlyContinue)) {
            New-Service -Name $name -BinaryPathName "`"$exe`"" -DisplayName 'OP8 Wi-Fi calling' -StartupType Automatic -Description 'Carries the phone''s calls over Wi-Fi for the modem (op8mdm). Switched in the OP8 Dialer.' | Out-Null
        }
        & sc.exe failure $name reset= 86400 actions= restart/10000/restart/60000/restart/300000 | Out-Null; $out.failure = $LASTEXITCODE
        if (-not (Test-Path -LiteralPath $key)) { New-Item -Path $key -Force | Out-Null }
        if ($null -eq (Get-ItemProperty -LiteralPath $key).Mode) { New-ItemProperty -LiteralPath $key -Name Mode -PropertyType DWord -Value $Mode | Out-Null }
    }
    $c = Get-CimInstance Win32_Service -Filter "Name='$name'"
    $out.service = if ($c) { "$($c.State) $($c.StartMode)" } else { 'none' }
    if ($c -and $c.ProcessId) { $p = Get-Process -Id $c.ProcessId; $out.cpuSeconds = [Math]::Round($p.TotalProcessorTime.TotalSeconds, 1); $out.memoryMB = [int]($p.WorkingSet64 / 1MB) }
    $k = Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue
    $out.mode = "$($k.Mode) / SIM 1: $($k.Mode1) / SIM 2: $($k.Mode2)" # (Mode: the option from before each card had its own)
    if (Test-Path -LiteralPath $exe) {
        $out.exe = (Get-FileHash $exe).Hash.Substring(0, 16).ToLowerInvariant()
        $out.writers = @((Get-Acl $exe).Access | ? { $_.AccessControlType -eq 'Allow' -and ($_.FileSystemRights -band 2) } | % { "$($_.IdentityReference)" })
    }
} catch { $out.error = "$_".Substring(0, [Math]::Min(300, "$_".Length)) }
$out | ConvertTo-Json -Compress -Depth 4
