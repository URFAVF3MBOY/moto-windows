param([Parameter(Mandatory)][int]$Disk, [Parameter(Mandatory)][int]$Gb, [Parameter(Mandatory)][string]$Esp, [Parameter(Mandatory)][string]$Win)
$ErrorActionPreference = "Stop"
$d = Get-Disk -Number $Disk
if ($d.FriendlyName -notlike "*File-Stor*" -or $d.LogicalSectorSize -ne 4096) { throw "disk $Disk is not the phone" }
$parts = Get-Partition -DiskNumber $Disk
$boot = @($parts | Where-Object { $_.GptType -eq "{c12a7328-f81f-11d2-ba4b-00a0c93ec93b}" })
$old = @($parts | Where-Object { ($_ | Get-Volume -ErrorAction SilentlyContinue).FileSystemLabel -like "WINMOTO*" })
if ($boot.Count -ne 1) { throw "expected one EFI partition, found $($boot.Count)" }
if ($old.Count -ne 1) { throw "expected one Windows, found $($old.Count): a third one isn't supported" }
$old = $old[0]
$room = [int64]$Gb * 1GB
$tmp = [char[]](68..82) | ForEach-Object { [string]$_ } | Where-Object { (Get-PSDrive -PSProvider FileSystem).Name -notcontains $_ -and $_ -ne $Esp -and $_ -ne $Win } | Select-Object -First 1
Add-PartitionAccessPath -DiskNumber $Disk -PartitionNumber $old.PartitionNumber -AccessPath "${tmp}:\"
try {
    if (Test-Path "${tmp}:\hiberfil.sys") {
        $f = [IO.File]::Open("${tmp}:\hiberfil.sys", "Open", "Read", "ReadWrite")
        $b = New-Object byte[] 4; [void]$f.Read($b, 0, 4); $f.Close()
        if ([Text.Encoding]::ASCII.GetString($b) -match "(?i)hibr|rstr") { throw "the old Windows is hibernated: start it, choose Restart, then try again" }
    }
    & chkdsk.exe "${tmp}:" | Out-Null
    if ($LASTEXITCODE -gt 2) { throw "the old Windows' disk has errors: start it, run chkdsk C: /f, restart it, then try again" }
    $min = (Get-PartitionSupportedSize -DiskNumber $Disk -PartitionNumber $old.PartitionNumber).SizeMin
    $new = $old.Size - $room
    if ($new -lt $min + 2GB) { throw "only $([math]::Floor(($old.Size - $min - 2GB) / 1GB)) GB can be taken from the old Windows" }
    Resize-Partition -DiskNumber $Disk -PartitionNumber $old.PartitionNumber -Size $new
} finally { Remove-PartitionAccessPath -DiskNumber $Disk -PartitionNumber $old.PartitionNumber -AccessPath "${tmp}:\" }
$p = New-Partition -DiskNumber $Disk -UseMaximumSize -GptType "{ebd0a0a2-b9e5-4433-87c0-68b6b72699c7}"
$p | Format-Volume -FileSystem NTFS -NewFileSystemLabel WINMOTO2 -Confirm:$false | Out-Null
Add-PartitionAccessPath -DiskNumber $Disk -PartitionNumber $p.PartitionNumber -AccessPath "${Win}:\"
Add-PartitionAccessPath -DiskNumber $Disk -PartitionNumber $boot[0].PartitionNumber -AccessPath "${Esp}:\"
Copy-Item "${Esp}:\EFI\Microsoft\Boot\BCD" "${Esp}:\EFI\Microsoft\Boot\BCD-before-second" -Force
"  old Windows $([math]::Round($new / 1GB)) GB, new one $([math]::Round($p.Size / 1GB)) GB"
