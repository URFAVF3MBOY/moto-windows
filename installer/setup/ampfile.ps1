param([Parameter(Mandatory)][string]$Acf, [Parameter(Mandatory)][string]$Out, [int[]]$Mohm)
$ErrorActionPreference = "Stop"
$d = [IO.File]::ReadAllBytes($Acf)
$addresses = 0x34, 0x37
$regs = 96; $programSize = 2048; $settingsSize = 1024
$re = 0x9D00; $ra = 0x9D02

function U16($b, $o) { [int][BitConverter]::ToUInt16($b, $o) }
function U32($b, $o) { [long][BitConverter]::ToUInt32($b, $o) }
function Get-Part($b, $o, $n) { if ($o -lt 0 -or $n -lt 0 -or $o + $n -gt $b.Length) { throw "$Acf is damaged" }; $r = New-Object byte[] $n; [Array]::Copy($b, $o, $r, 0, $n); , $r }

function Get-Files($dev) {
    $count = U32 $d 0x38; $first = U32 $d 0x3C
    for ($i = 0; $i -lt $count; $i++) {
        $e = $first + 64 * $i
        if (((U32 $d ($e + 20)) -band 0xFFFF) -ne $dev -or ((U32 $d ($e + 24)) -shr 16) -ne 0 -or (U32 $d ($e + 28)) -ne 7) { continue }
        $b = Get-Part $d (U32 $d ($e + 36)) (U32 $d ($e + 32))
        $files = @{}
        for ($k = 0; $k -lt (U32 $b 60); $k++) {
            $o = 60 + (U32 $b (64 + 8 * $k))
            $files[[int](U32 $b ($o + 8))] = Get-Part $b ($o + 60) (U32 $b ($o + 16))
        }
        return $files
    }
    throw "nothing for amplifier $dev in $Acf"
}

function Get-Words($b, $max) {
    if ($b[2] -eq 0 -and $b[3] -eq 0) { $base = (U32 $b 0) -band 0xFFFF } else { $base = U32 $b 4 }
    $n = ($b.Length - 12) -shr 1
    if ($n -gt $max) { throw "$Acf`: a part is too long" }
    [pscustomobject]@{ Base = [uint32]$base; Count = [uint32]$n; Data = (Get-Part $b 12 (2 * $n)) }
}

$ms = New-Object IO.MemoryStream
$w = New-Object IO.BinaryWriter $ms
$w.Write([Text.Encoding]::ASCII.GetBytes("MWAMP002")); $w.Write([uint32]2); $w.Write([uint32]0)
for ($dev = 0; $dev -lt 2; $dev++) {
    $f = Get-Files $dev
    foreach ($kind in 0, 16, 33) { if (-not $f.ContainsKey($kind)) { throw "$Acf`: part $kind is missing" } }
    $n = [int](U32 $f[0] 0)
    if ($n -gt $regs) { throw "$Acf`: too many registers" }
    $program = Get-Words $f[33] $programSize
    $settings = Get-Words $f[16] $settingsSize
    if ($Mohm) {
        $line = U32 $settings.Data (2 * ($ra - $settings.Base))
        $value = [uint32][math]::Floor(($Mohm[$dev] + [math]::Floor($line * 1000 / 4096)) * 4096 / 1000)
        [BitConverter]::GetBytes($value).CopyTo($settings.Data, 2 * ($re - $settings.Base))
    }
    foreach ($v in $addresses[$dev], $n, $program.Base, $program.Count, $settings.Base, $settings.Count) { $w.Write([uint32]$v) }
    $w.Write((Get-Part $f[0] 4 (4 * $n))); $w.Write((New-Object byte[] (4 * ($regs - $n))))
    $w.Write($program.Data); $w.Write((New-Object byte[] (2 * ($programSize - $program.Count))))
    $w.Write($settings.Data); $w.Write((New-Object byte[] (2 * ($settingsSize - $settings.Count))))
}
[IO.File]::WriteAllBytes($Out, $ms.ToArray())
