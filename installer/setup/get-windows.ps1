param([string]$Iso)
$ErrorActionPreference = "Stop"
$url = "https://archive.org/download/tiny11_25H2/tiny11_25H2_Oct25_arm64.iso"
$size = 5554755584
$sha1 = "8cc7db18c182917e6feb69ae442354bf43fca02c"
$dir = Join-Path (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)) "download"
New-Item -ItemType Directory -Force $dir | Out-Null
$own = [bool]$Iso
if (-not $own) { $Iso = Join-Path $dir "tiny11_25H2_Oct25_arm64.iso" }
$wim = Join-Path $dir ([IO.Path]::GetFileNameWithoutExtension($Iso) + ".wim")
if (Test-Path -LiteralPath $wim) { "Using $wim"; exit 0 }

function Get-Free { (New-Object IO.DriveInfo ([IO.Path]::GetPathRoot($dir))).AvailableFreeSpace }
function Get-File($from, $to, $total, [string[]]$more = @()) {
    $p = Start-Process curl.exe -ArgumentList (@("-sS", "-L", "--fail", "--retry", "5", "-C", "-") + $more + @("-o", "`"$to`"", $from)) -NoNewWindow -PassThru
    $null = $p.Handle
    $seen = New-Object Collections.Queue
    try {
        do {
            $done = $p.WaitForExit(1000)
            $n = if (Test-Path -LiteralPath $to) { (New-Object IO.FileInfo $to).Length } else { 0 }
            $now = [DateTime]::UtcNow
            $seen.Enqueue(@($now, $n)); while ($seen.Count -gt 11) { [void]$seen.Dequeue() }
            $first = $seen.Peek(); $sec = ($now - $first[0]).TotalSeconds
            $rate = if ($sec -gt 0) { ($n - $first[1]) / $sec } else { 0 }
            $left = if ($n -ge $total) { "done" } elseif ($rate -gt 1000) { $min = ($total - $n) / $rate / 60; if ($min -lt 1) { "less than a minute left" } else { "about {0:N0} min left" -f $min } } else { "waiting..." }
            $line = "  {0,3}%   {1:N2} of {2:N2} GB   {3:N1} MB/s   {4}" -f [math]::Floor(100 * $n / $total), ($n / 1GB), ($total / 1GB), ($rate / 1MB), $left
            Write-Host ("`r" + $line.PadRight(75)) -NoNewline
        } until ($done)
    } finally { if (-not $p.HasExited) { $p.Kill() }; Write-Host "" }
    $p.ExitCode
}

if (-not $own) {
    $have = if (Test-Path -LiteralPath $Iso) { (Get-Item -LiteralPath $Iso).Length } else { 0 }
    if ((Get-Free) -lt 2 * $size - $have + 1GB) { throw "about $([math]::Ceiling((2 * $size - $have) / 1GB) + 1) GB have to be free on $([IO.Path]::GetPathRoot($dir))" }
    if ($have -lt $size) {
        "Downloading tiny11 25H2 ARM64 (5.2 GB) from archive.org..."
        for ($i = 1; $i -le 20; $i++) {
            if ((Get-File $url $Iso $size) -eq 0) { break }
            if ($i -eq 20) { throw "the download failed, start this step again to go on with it" }
            Start-Sleep 5
        }
    }
    "Checking the download..."
    $is = (Get-FileHash -LiteralPath $Iso -Algorithm SHA1).Hash
    if ($is -ne $sha1) { Remove-Item -LiteralPath $Iso; throw "the download is damaged (checksum) and was deleted, start this step again" }
}

"Unpacking install.wim..."
$part = "$wim.part"
Remove-Item -LiteralPath $part -ErrorAction SilentlyContinue
$7z = @("$env:ProgramFiles\7-Zip\7z.exe", "${env:ProgramFiles(x86)}\7-Zip\7z.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
if ($7z) {
    $tmp = Join-Path $dir "unpack"
    Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
    & $7z e $Iso "-o$tmp" "sources\install.wim" "sources\install.esd" -y -bso0 -bsp1
    $got = Get-ChildItem $tmp -File -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($LASTEXITCODE -or -not $got) { throw "7-Zip could not get install.wim out of $Iso" }
    Move-Item -LiteralPath $got.FullName $part
    Remove-Item -LiteralPath $tmp -Recurse -Force
} else {
    $img = Mount-DiskImage -ImagePath $Iso -NoDriveLetter -PassThru
    $link = Join-Path $dir "iso"
    try {
        $vol = ($img | Get-Volume).Path
        & cmd.exe /d /c mklink /d "$link" "$vol" | Out-Null
        $got = "install.wim", "install.esd" | ForEach-Object { "$link\sources\$_" } | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
        if (-not $got) { throw "no install.wim in $Iso" }
        Copy-Item -LiteralPath $got $part
    } finally {
        if (Test-Path -LiteralPath $link) { & cmd.exe /d /c rmdir "$link" }
        Dismount-DiskImage -ImagePath $Iso | Out-Null
    }
}
Move-Item -LiteralPath $part $wim
"Ready: $wim"
