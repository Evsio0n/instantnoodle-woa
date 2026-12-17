# C:\op8\usb-start.ps1 -- USB host on the primary port at boot (run by C:\op8\usb-start.cmd from the OP8UsbStart task).
# Order matters: SMMU stream 0 must be routed before the controller runs as a host (no route = DMA fault, #96 900E), and
# the route is never taken away again. Never read the DWC3 registers from here: with URS owning the controller an idle
# controller's bus is not voted and a read hangs the phone.
$svc = 'HKLM:\SYSTEM\CurrentControlSet\Services\op8usb'
$urs = 'ACPI\QCOM0497\0'
# Only the initial USB stream routing shares setup resources with the DSPs.
# A volatile key identifies this boot even if the wall clock changes after Wi-Fi joins.
function Publish-UsbBootPhase([string]$phase) {
  $parent=[Microsoft.Win32.Registry]::LocalMachine.CreateSubKey('SOFTWARE\OP8Board')
  try {
    $key=$parent.CreateSubKey('UsbBootPhaseV1',$true,[Microsoft.Win32.RegistryOptions]::Volatile)
    try{$key.SetValue('Phase',$phase,[Microsoft.Win32.RegistryValueKind]::String)}finally{$key.Dispose()}
  }finally{$parent.Dispose()}
}
Publish-UsbBootPhase 'WaitingForUrs'
function Log($m) { "{0} {1}" -f (Get-Date -Format HH:mm:ss), $m }
function Op8Usb($mode) {
  sc.exe stop op8usb 2>&1 | Out-Null
  Set-ItemProperty $svc -Name Mode -Value $mode -Type DWord
  Remove-ItemProperty $svc -Name Routed -ErrorAction SilentlyContinue
  sc.exe start op8usb 2>&1 | Out-Null
  Start-Sleep -Milliseconds 500
  (Get-ItemProperty $svc).Err
}
for ($i = 0; $i -lt 60; $i++) { $d = Get-PnpDevice -InstanceId $urs -ErrorAction SilentlyContinue; if ($d -and $d.Status -eq 'OK') { break }; Start-Sleep 1 }
if (-not $d -or $d.Status -ne 'OK') { Publish-UsbBootPhase 'UrsUnavailable'; Log "URS0 not started ($($d.Status)): USB host left off"; exit 1 }
$routeLock=[Threading.EventWaitHandle]::new($true,[Threading.EventResetMode]::AutoReset,'Global\OP8SmmuRouteV1')
$routeOwned=$false
try {
  $routeOwned=$routeLock.WaitOne([TimeSpan]::FromSeconds(90))
  if(!$routeOwned){throw 'SMMU route event timed out; a prior owner may have stopped mid-write'}
  Log 'SMMU route lock acquired for USB stream 0'
  $e=Op8Usb 2; $r=(Get-ItemProperty $svc).Routed
} catch {
  Publish-UsbBootPhase 'RouteFailed'
  Log ("USB stream route refused: " + $_.Exception.Message)
  exit 3
} finally {
  if($routeOwned){[void]$routeLock.Set();Log 'SMMU route lock released'}
  $routeLock.Dispose()
}
if ($r -eq 1 -and $e -eq 0) {Publish-UsbBootPhase 'Routed'} else {Publish-UsbBootPhase 'RouteFailed'}
Log "op8usb Mode 2 (SMMU stream 0): error $e, routed $r"
if ($r -ne 1) { Log "stream 0 not routed: USB host left off"; exit 2 }
$dp = "HKLM:\SYSTEM\CurrentControlSet\Enum\$urs\Device Parameters"
Set-ItemProperty $dp -Name DisableVBusManagement -Value 1 -Type DWord
$u = 'HKLM:\SYSTEM\CurrentControlSet\Control\USB'
Set-ItemProperty $u -Name RoleSwitchMode -Value 1 -Type DWord
$o = pnputil /restart-device $urs 2>&1
Set-ItemProperty $u -Name RoleSwitchMode -Value 4 -Type DWord   # the next boot starts with no role again
Log ("URS restart: " + (($o | Select-String 'restarted|failed|error') -join ' '))
for ($i = 0; $i -lt 30; $i++) {
  $h = Get-PnpDevice -PresentOnly | Where-Object InstanceId -like 'URS\*HOST*'
  $rh = Get-PnpDevice -PresentOnly | Where-Object InstanceId -like 'USB\ROOT_HUB30\*'
  if ($h -and $rh) { break }; Start-Sleep 1
}
Log "host controller $($h.Status), root hub $($rh.Status)"
$changed = $false
foreach ($w in Get-CimInstance -Namespace root\wmi -ClassName MSPower_DeviceEnable) {
  foreach ($id in @($h.InstanceId, $rh.InstanceId)) {
    if ($id -and $w.InstanceName -like "$id*" -and $w.Enable) { Set-CimInstance -InputObject $w -Property @{Enable = $false}; $changed = $true; Log "idle power-down off: $id" }
  }
}
if ($changed -and $h) { pnputil /restart-device $h.InstanceId 2>&1 | Out-Null; Log "host controller restarted for the idle setting" }
$e = Op8Usb 6
Log "op8usb Mode 6 (Type-C dual role, VBUS from the PMIC for an OTG sink): error $e"
sc.exe stop op8usb 2>&1 | Out-Null
# USB-C DisplayPort Alt Mode keeper (op8pd.sys Mode 10 as op8pdk): PD only when the phone is the power source to an
# adapter; HPD goes to qcdx through GPU0.OPDN on the -dp image. Create C:\op8\nodp to skip.
if (-not (Test-Path C:\op8\nodp)) {
  sc.exe stop op8pdk 2>&1 | Out-Null
  Set-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\op8pdk' -Name Mode -Value 10 -Type DWord
  sc.exe start op8pdk 2>&1 | Out-Null
  Log "DP Alt Mode keeper started (op8pdk)"
}
# SMMU fault watch (op8usb Mode 8 under its own service, so it keeps the marker): see op8usb.c Mode 8
if (-not (Test-Path C:\op8\nowatch)) {
  sc.exe stop op8usbw 2>&1 | Out-Null
  Set-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\op8usbw' -Name Mode -Value 8 -Type DWord
  sc.exe start op8usbw 2>&1 | Out-Null
  Log "SMMU fault watch started (op8usbw)"
}
Log "done"
