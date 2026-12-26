# SPDX-License-Identifier: MIT
# Runs on the phone: compiles one app with the compiler Windows brings (C# 5), nothing downloaded.
#   build.ps1 -App Dialer|Chat [-To folder]     the program goes to <To>\<App>\new\
param([Parameter(Mandatory)][ValidateSet('Dialer','Chat')][string]$App, [string]$To = (Join-Path $env:ProgramData 'Op8\Apps'))
$src = $PSScriptRoot; $out = Join-Path $To $App
$name = @{ Dialer = 'OP8Dialer'; Chat = 'OP8Messages' }[$App]; $dir = @{ Dialer = 'dialer'; Chat = 'messages' }[$App]
$f = Join-Path $env:SystemRoot 'Microsoft.NET\FrameworkArm64\v4.0.30319'
New-Item -ItemType Directory -Force "$out\new" | Out-Null
$a = @('/nologo', '/utf8output', '/codepage:65001', '/optimize+', '/target:winexe', '/platform:x64', '/warn:4', '/nowarn:1701,1702', "/out:$out\new\$name.exe",
    "/win32manifest:$src\shared\app.manifest", "/win32icon:$src\$dir\app.ico")
$a += Get-ChildItem "$env:SystemRoot\System32\WinMetadata\*.winmd" | % { "/r:$($_.FullName)" }
$a += 'System.Runtime', 'System.Runtime.InteropServices.WindowsRuntime', 'System.Threading.Tasks', 'System.Collections', 'System.ObjectModel', 'System.Xaml', 'System.Xml', 'System.Drawing', 'System.Windows.Forms', 'System.Security' | % { "/r:$f\$_.dll" }
$a += 'PresentationCore', 'PresentationFramework', 'WindowsBase', 'UIAutomationTypes', 'UIAutomationProvider' | % { "/r:$f\WPF\$_.dll" }
foreach ($d in 'shared', $dir) {
    Get-ChildItem "$src\$d" -Recurse -File | % {
        if ($_.Extension -eq '.cs') { $a += $_.FullName }
        if ($_.Extension -eq '.xaml') {
            $id = $_.FullName.Substring("$src\$d\".Length).Replace('\', '/')
            if ($d -eq 'shared') { $id = "Shared/$id" }   # the name the programs ask for
            $a += "/resource:$($_.FullName),$id"
        }
    }
}
[IO.File]::WriteAllLines("$out\build.rsp", [string[]]($a | % { if ($_ -match ' ') { '"' + $_ + '"' } else { $_ } }))
& "$f\csc.exe" /noconfig "@$out\build.rsp" /r:mscorlib.dll "/r:$f\System.dll" "/r:$f\System.Core.dll"
if ($LASTEXITCODE) { "FAILED $LASTEXITCODE"; exit 1 }
# (compiled under its own name in new\, because the XAML names the assembly)
# csc 5 cannot say ARM64: its x64 program has the same layout, and the machine field makes Windows run it natively
$b = [IO.File]::ReadAllBytes("$out\new\$name.exe"); $o = [BitConverter]::ToInt32($b, 60) + 4
if ([BitConverter]::ToUInt16($b, $o) -ne 0x8664) { 'FAILED: not the x64 program expected'; exit 1 }
$b[$o] = 0x64; $b[$o + 1] = 0xAA
[IO.File]::WriteAllBytes("$out\new\$name.exe", $b) # (copy it to <To>\<App>\ when the running one is closed)
"OK new\$name.exe $($b.Length) $((Get-FileHash "$out\new\$name.exe").Hash.Substring(0, 16))"
