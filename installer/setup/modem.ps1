param([Parameter(Mandatory)][string]$Win, [string]$Adb = "adb")
$ErrorActionPreference = "Stop"
$to = "$($Win.TrimEnd(':')):\mwgpu\md"
$tar = "$env:SystemRoot\System32\tar.exe"
$t = "/data/local/tmp/mw/modem.tmp"
$tmp = Join-Path ([IO.Path]::GetTempPath()) "mw-modem-$PID"
$from = [ordered]@{ Z = "/mnt/vendor/nvdata/md"; X = "/mnt/vendor/protect_f/md"; Y = "/mnt/vendor/protect_s/md"; S = "/mnt/vendor/nvcfg" }

function Invoke-Root($cmd) { & $Adb shell "su -c '$cmd'" }
function Get-Root($cmd, $out) {
    $want = ([string](Invoke-Root "mkdir -p /data/local/tmp/mw; rm -f $t; touch $t; chmod 600 $t; chown shell $t; $cmd > $t && sha256sum $t")).Trim().Split(" ")[0]
    & { $ErrorActionPreference = "Continue"; & $Adb pull $t $out 2>&1 | Out-Null }
    if ($want.Length -ne 64 -or -not (Test-Path $out) -or (Get-FileHash $out).Hash -ne $want) { throw "could not read the modem's files from the phone" }
}

try {
    if (-not (Test-Path $tar)) { throw "this PC's Windows has no tar.exe (Windows 10 1803 or newer has it)" }
    New-Item -ItemType Directory -Force $tmp, "$tmp\md" | Out-Null
    foreach ($d in $from.Keys) {
        Get-Root "tar -cf - --exclude=lost+found --exclude=*SYS* -C $($from[$d]) ." "$tmp\$d.tar"
        New-Item -ItemType Directory -Force "$tmp\md\MD-$d" | Out-Null
        & $tar -xf "$tmp\$d.tar" -C "$tmp\md\MD-$d"
        if ($LASTEXITCODE) { throw "could not unpack $($from[$d])" }
    }
    foreach ($d in "O", "Q", "U", "V") { New-Item -ItemType Directory -Force "$tmp\md\MD-$d" | Out-Null }
    if (-not (Get-ChildItem "$tmp\md\MD-Z\NVRAM\NVD_IMEI" -File -ErrorAction SilentlyContinue)) { throw "the modem's settings are not where they should be" }

    $slot = ([string](& $Adb shell "getprop ro.boot.slot_suffix")).Trim()
    if ($slot -notin "_a", "_b") { throw "slot unknown" }
    Get-Root "cat /dev/block/by-name/md1img$slot" "$tmp\md1img"
    $f = [IO.File]::OpenRead("$tmp\md1img")
    try {
        $h = New-Object byte[] 512; $at = 0L; $found = $false
        while ($at + 512 -le $f.Length) {
            $f.Position = $at
            if ($f.Read($h, 0, 512) -ne 512 -or [BitConverter]::ToUInt32($h, 0) -ne 0x58881688) { break }
            $size = [long][BitConverter]::ToUInt32($h, 4)
            $name = [Text.Encoding]::ASCII.GetString($h, 8, 32).Split([char]0)[0]
            if ($name -eq "md1drdi") {
                if ($at + 512 + $size -gt $f.Length) { break }
                $b = New-Object byte[] $size; $n = 0
                while ($n -lt $size) { $k = $f.Read($b, $n, $size - $n); if (-not $k) { throw "the modem's firmware ends too early" }; $n += $k }
                [IO.File]::WriteAllBytes("$tmp\md\drdi.bin", $b); $found = $true; break
            }
            $at += (512 + $size + 15) -band -bnot 15L
        }
    } finally { $f.Close() }
    if (-not $found) { throw "no radio table in the modem's firmware" }

    New-Item -ItemType Directory -Force $to | Out-Null
    & icacls.exe $to /inheritance:r /grant "*S-1-5-18:(OI)(CI)F" /grant "*S-1-5-32-544:(OI)(CI)F" | Out-Null
    if ($LASTEXITCODE) { throw "could not protect $to" }
    Get-ChildItem $to -Directory -Filter "MD-*" | Remove-Item -Recurse -Force
    Get-ChildItem "$tmp\md" | Copy-Item -Destination $to -Recurse -Force
    "  modem files: $(@(Get-ChildItem $to -Recurse -File).Count), from this phone"
} finally {
    Invoke-Root "rm -f $t" | Out-Null
    Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
}
