param([Parameter(Mandatory)][int]$Disk)
$ErrorActionPreference = "Stop"
$n = 0
foreach ($p in Get-Partition -DiskNumber $Disk) {
    $name = $null
    if ($p.GptType -eq "{c12a7328-f81f-11d2-ba4b-00a0c93ec93b}") { $name = "ESP" }
    elseif (($p | Get-Volume -ErrorAction SilentlyContinue).FileSystemLabel -like "WINMOTO*") { $n++; $name = if ($n -eq 1) { "WIN" } else { "WIN$n" } }
    if (-not $name) { continue }
    $l = [string]$p.DriveLetter
    if ($l -notmatch "[A-Z]") {
        $used = (Get-PSDrive -PSProvider FileSystem).Name
        $l = [char[]](80..90) | ForEach-Object { [string]$_ } | Where-Object { $used -notcontains $_ } | Select-Object -First 1
        Add-PartitionAccessPath -DiskNumber $Disk -PartitionNumber $p.PartitionNumber -AccessPath "${l}:\"
    }
    "$name $l"
}
