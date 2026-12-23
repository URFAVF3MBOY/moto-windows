param([string]$Ip, [int]$Port = 5900)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Resolve-Path (Join-Path $here "..\..")
$pwfile = Join-Path $root "notes\vnc.txt"
$viewer = Join-Path $root "build-out\vnc\tvnviewer.exe"
if (-not (Test-Path $pwfile)) { throw "no notes\vnc.txt: run install-vnc.ps1 first" }
if (-not (Test-Path $viewer)) { throw "no ${viewer}: run install-vnc.ps1 first" }
$lines = @(Get-Content $pwfile)
$pw = $lines[0].Trim()

function Test-Vnc([string[]]$hosts, [int]$ms) {
    $tries = foreach ($h in $hosts) {
        $c = New-Object Net.Sockets.TcpClient
        [pscustomobject]@{ Host = $h; Client = $c; Task = $c.ConnectAsync($h, 5900) }
    }
    try { [Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]]@($tries.Task), $ms) | Out-Null } catch {}
    $ok = $tries | Where-Object { $_.Task.Status -eq "RanToCompletion" -and $_.Client.Connected } | ForEach-Object Host
    $tries | ForEach-Object { $_.Client.Dispose() }
    $ok
}

if (-not $Ip -and $lines.Count -gt 1 -and (Test-Vnc @($lines[1].Trim()) 10000)) { $Ip = $lines[1].Trim() }
if (-not $Ip) {
    $mine = Get-NetIPAddress -AddressFamily IPv4 | Where-Object {
        $_.PrefixOrigin -in "Dhcp", "Manual" -and $_.IPAddress -notlike "169.254.*" -and $_.IPAddress -ne "127.0.0.1" -and
        $_.InterfaceAlias -notlike "vEthernet*" -and $_.PrefixLength -ge 24 }
    foreach ($a in $mine) {
        $base = ($a.IPAddress -split "\.")[0..2] -join "."
        "scanning $base.0/24 for VNC..."
        $found = Test-Vnc (1..254 | ForEach-Object { "$base.$_" } | Where-Object { $_ -ne $a.IPAddress }) 10000
        if ($found) { $Ip = @($found)[0]; break }
    }
}
if (-not $Ip) { throw "no VNC server found: is Windows booted and connected to the same Wi-Fi?" }
"phone at $Ip"
if ($Ip -ne "127.0.0.1") { Set-Content -Encoding ascii $pwfile @($pw, $Ip) }
$q = if ($Ip -eq "127.0.0.1") { @("-jpegimagequality=7", "-compressionlevel=1") } else { @("-jpegimagequality=2", "-compressionlevel=9") }
Start-Process $viewer -ArgumentList (@("-host=$Ip", "-port=$Port", "-password=$pw", "-scale=auto", "-encoding=tight") + $q)
