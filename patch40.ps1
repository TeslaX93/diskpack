# Sets OS and subsystem version 4.0 in the PE header (Windows 95 / NT 4.0)
param([string]$File)
$ErrorActionPreference = 'Stop'
$p = (Resolve-Path $File).Path
$b = [IO.File]::ReadAllBytes($p)
$pe = [BitConverter]::ToInt32($b, 0x3C)
$opt = $pe + 24
if ([BitConverter]::ToUInt16($b, $opt) -ne 0x10B) { throw 'Not a 32-bit PE file' }
foreach ($o in 40, 48) { $b[$opt+$o] = 4; $b[$opt+$o+1] = 0; $b[$opt+$o+2] = 0; $b[$opt+$o+3] = 0 }
[IO.File]::WriteAllBytes($p, $b)
