# SPDX-License-Identifier: MIT
# 2.8 seconds, stereo, 48 kHz, 16-bit signed PCM, 1 kHz at -20 dBFS.
$rate = 48000; $peak = 3277
$frames = [int]($rate * 2.8)
$data = New-Object byte[] ($frames * 4)
for ($i = 0; $i -lt $frames; $i++) {
  $t = $i / $rate
  $s = [int16]([Math]::Round($peak * [Math]::Sin(2 * [Math]::PI * 1000 * $t)))
  $l = 0; $r = 0
  if ($t -lt 1.2) { $l = $s } elseif ($t -ge 1.6) { $r = $s }
  [BitConverter]::GetBytes([int16]$l).CopyTo($data, $i * 4); [BitConverter]::GetBytes([int16]$r).CopyTo($data, $i * 4 + 2)
}
# Keep the generated RIFF in memory. SoundPlayer uses the Windows default render endpoint.
$ms = New-Object IO.MemoryStream; $w = New-Object IO.BinaryWriter $ms
$w.Write([Text.Encoding]::ASCII.GetBytes('RIFF')); $w.Write([int](36 + $data.Length)); $w.Write([Text.Encoding]::ASCII.GetBytes('WAVEfmt '))
$w.Write([int]16); $w.Write([int16]1); $w.Write([int16]2); $w.Write([int]$rate); $w.Write([int]($rate * 4)); $w.Write([int16]4); $w.Write([int16]16)
$w.Write([Text.Encoding]::ASCII.GetBytes('data')); $w.Write([int]$data.Length); $w.Write($data); $w.Flush()
$ms.Position = 0
$player = [System.Media.SoundPlayer]::new($ms)
try {
  $t0 = Get-Date
  $player.PlaySync()
  "Played the stereo channel check in $([int]((Get-Date) - $t0).TotalMilliseconds) ms."
} finally {
  $player.Dispose()
  $w.Dispose()
  $ms.Dispose()
}
