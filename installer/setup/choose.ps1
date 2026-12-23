param([Parameter(Mandatory)][string]$Bcd)
$ErrorActionPreference = "Stop"
$id = $null; $list = @()
foreach ($l in & bcdedit.exe /store $Bcd /enum osloader /v) {
    if ($l -match "^\S+\s+(\{[0-9a-f-]{36}\})\s*$" -and -not $id) { $id = $Matches[1]; $list += [pscustomobject]@{ Id = $id; Name = "" } }
    elseif ($l -match "^description\s+(.+)$") { $list[-1].Name = $Matches[1] }
    elseif ($l -match "^\s*$") { $id = $null }
}
if ($list.Count -lt 2) { "There is only one Windows."; return }
for ($i = 0; $i -lt $list.Count; $i++) { "  $($i + 1)  $($list[$i].Name)" }
$n = Read-Host "Which one starts"
if ($n -notmatch "^\d+$" -or [int]$n -lt 1 -or [int]$n -gt $list.Count) { "Nothing changed."; return }
& bcdedit.exe /store $Bcd /default $list[[int]$n - 1].Id
