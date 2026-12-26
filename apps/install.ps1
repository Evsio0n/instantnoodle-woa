# SPDX-License-Identifier: MIT
# Two shortcuts on the common desktop (needs an administrator). Nothing starts by itself.
param([string]$To = (Join-Path $env:ProgramData 'Op8\Apps'))
$w = New-Object -ComObject WScript.Shell; $desk = [Environment]::GetFolderPath('CommonDesktopDirectory')
foreach ($a in @('OP8 Dialer', 'Dialer\OP8Dialer.exe'), @('OP8 Messages', 'Chat\OP8Messages.exe')) {
    $l = $w.CreateShortcut((Join-Path $desk "$($a[0]).lnk")); $l.TargetPath = Join-Path $To $a[1]; $l.WorkingDirectory = Split-Path $l.TargetPath; $l.Save()
    "$($a[0]).lnk -> $($l.TargetPath) exists $(Test-Path $l.TargetPath)"
}
