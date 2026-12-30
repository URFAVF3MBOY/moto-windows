param([Parameter(Mandatory)][string]$Win, [string]$Adb = "adb", [string]$Dism = "dism.exe", [switch]$Rescue)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $here
$W = "$($Win.TrimEnd(':')):"
$sys = "$W\Windows\System32"
if (-not (Test-Path "$sys\config\SYSTEM")) { throw "no Windows on $W" }

function Invoke-Reg { & reg.exe @args | Out-Null; if ($LASTEXITCODE) { throw "reg $($args -join ' ') failed" } }
function Set-Dword($key, $name, $value) { Invoke-Reg add $key /v $name /t REG_DWORD /d $value /f }
function Use-Hive($name, [scriptblock]$body) {
    Invoke-Reg load "HKLM\MW$name" "$sys\config\$name"
    try { & $body "HKLM\MW$name" } finally { [gc]::Collect(); & reg.exe unload "HKLM\MW$name" | Out-Null; if ($LASTEXITCODE) { throw "could not unload $name" } }
}

function Invoke-Dism { $o = & $Dism /English "/Image:$W\" @args; if ($LASTEXITCODE) { $o | Out-Host; throw "dism $($args -join ' ') failed" }; $o }
function Get-Package {
    $pub = $null
    foreach ($l in Invoke-Dism /Get-Drivers) {
        if ($l -match "^Published Name : (.+)$") { $pub = $Matches[1].Trim() }
        elseif ($l -match "^Original File Name : (.+)$") { [pscustomobject]@{ Name = [IO.Path]::GetFileNameWithoutExtension($Matches[1].Trim()); Inf = $pub } }
    }
}

if ($Rescue) {
    foreach ($p in Get-Package) { if ($p.Name -in "wifi", "sdcard", "gpu", "audio", "lte") { Invoke-Dism /Remove-Driver "/Driver:$($p.Inf)" | Out-Null; "out: $($p.Name)" } }
    Use-Hive SYSTEM {
        param($h)
        foreach ($s in "cpu", "gpu", "wifi", "wificxsampleclientkm", "sdcard", "audio", "bluetooth", "lte", "usbio", "mwusbd", "mwhost") {
            if (Test-Path "Registry::$h\ControlSet001\Services\$s") { Set-Dword "$h\ControlSet001\Services\$s" Start 4; "off: $s" }
        }
    }
    return
}

$manual = "$root\drivers-manual"
$have = @("wifi", "sdcard", "gpu", "audio", "lte", "cpu" | Where-Object { (Test-Path "$manual\$_\$_.sys") -and ($_ -eq "cpu" -or (Test-Path "$manual\$_\$_.inf")) })
if ($have -contains "gpu") {
    $gpu = @("gpud3dA.dll", "gpud3dX.dll", "gpuglA.dll", "gpuglX.dll" | ForEach-Object { "$manual\gpud3d\$_" }) +
           ("gpud3d.dll", "gpugl.dll", "pvr_vk.dll", "pvr_vkx.dll" | ForEach-Object { "$root\files\$_" })
    $need = $gpu + ("vulkan-1.dll", "fill.bin" | ForEach-Object { "$root\files\$_" })
    $miss = @($need | Where-Object { -not (Test-Path $_) })
    if ($miss) { "  GPU driver left out, missing: $($miss -join ', ')"; $have = @($have | Where-Object { $_ -ne "gpu" }) }
}
"wifi", "sdcard", "gpu", "audio", "lte", "cpu" | Where-Object { $have -notcontains $_ } | ForEach-Object { "  not here, left out: $_" }

function Copy-FromPhone($file, $out) {
    $t = "/data/local/tmp/mw/pull.tmp"
    $want = & $Adb shell "su -c 'cat $file > $t && chmod 644 $t && sha256sum $t'"
    & $Adb pull $t $out | Out-Null
    if (-not $want -or -not (Test-Path $out) -or (Get-FileHash $out).Hash -ne ([string]$want).Split(" ")[0]) { throw "could not read $file from the phone" }
    & $Adb shell "su -c 'rm -f $t'"
}

if ($have -contains "audio") {
    $acf = Join-Path ([IO.Path]::GetTempPath()) "mw-aw883xx_acf.bin"
    try {
        Copy-FromPhone /vendor/firmware/aw883xx_acf.bin $acf
        & "$here\ampfile.ps1" -Acf $acf -Out "$sys\drivers\audio.bin"
    } catch { "  sound left out: $_"; $have = @($have | Where-Object { $_ -ne "audio" }) }
    finally { Remove-Item $acf -ErrorAction SilentlyContinue }
}
if ($have -contains "lte") {
    try { & "$here\modem.ps1" -Win $W -Adb $Adb }
    catch { "  mobile data left out: $_"; $have = @($have | Where-Object { $_ -ne "lte" }) }
}
if ($have -contains "gpu") {
    New-Item -ItemType Directory -Force "$sys\pvr" | Out-Null
    $from = [ordered]@{ "/vendor/lib64/libsrv_um.so" = "pvr"; "/vendor/lib64/libusc.so" = "pvr"; "/vendor/lib64/libufwriter.so" = "pvr"
                        "/vendor/lib64/hw/vulkan.mtk.so" = "pvr"; "/system/lib64/libc++.so" = "pvr"; "/vendor/firmware/rgx.sh" = "pvr"; "/vendor/firmware/rgx.fw" = "drivers" }
    foreach ($f in $from.Keys) {
        Copy-FromPhone $f (Join-Path "$sys\$($from[$f])" ($f.Split("/")[-1]))
    }
    Copy-Item "$root\files\fill.bin" "$sys\pvr\" -Force
    Copy-Item $gpu "$sys\" -Force
    if (-not (Test-Path "$sys\vulkan-1.dll")) { Copy-Item "$root\files\vulkan-1.dll" "$sys\" }
    [IO.File]::WriteAllText("$sys\pvr_vk.json", '{ "file_format_version": "1.0.0", "ICD": { "library_path": "pvr_vk.dll", "api_version": "1.1.0" } }')
    [IO.File]::WriteAllText("$sys\pvr_vkx.json", '{ "file_format_version": "1.0.0", "ICD": { "library_path": "pvr_vkx.dll", "api_version": "1.1.0" } }')
    New-Item -ItemType Directory -Force "$W\mwgpu\logs" | Out-Null
    & icacls.exe "$W\mwgpu\logs" /grant "*S-1-1-0:(OI)(CI)F" /grant "*S-1-15-2-1:(OI)(CI)F" | Out-Null
    & icacls.exe "$W\mwgpu\logs" /setintegritylevel "(OI)(CI)low" | Out-Null
}
foreach ($d in $have) {
    if ($d -eq "cpu") { Copy-Item "$manual\$d\$d.sys" "$sys\drivers\" -Force }
    else { Invoke-Dism /Add-Driver "/Driver:$manual\$d\$d.inf" /ForceUnsigned | Out-Null }
    "  built in: $d"
}

$btNv = $btAddr = $null
if (Test-Path "$root\drivers\bluetooth\bluetooth.sys") {
    $t = Join-Path ([IO.Path]::GetTempPath()) "mw-bt.bin"
    try {
        Copy-FromPhone /mnt/vendor/nvdata/APCFG/APRDEB/BT_Addr $t
        $b = [IO.File]::ReadAllBytes($t)
        if ($b.Length -eq 440) { $btNv = -join ($b | ForEach-Object { $_.ToString("x2") }) } else { "  Bluetooth: usual radio settings (the phone's have $($b.Length) bytes)" }
    } catch { "  Bluetooth: usual radio settings ($_)" }
    finally { Remove-Item $t -ErrorAction SilentlyContinue }
    $a = ([string](& $Adb shell "su -c 'settings get secure bluetooth_address'")).Trim() -replace ":", ""
    if ($a -match "^[0-9A-Fa-f]{12}$") { $btAddr = $a }
}

$usb = "$root\files\usb"
$haveUsb = Test-Path "$usb\usbio.sys"
if ($haveUsb) {
    New-Item -ItemType Directory -Force "$W\mwgpu\logs" | Out-Null
    Copy-Item "$usb\*.exe" "$W\mwgpu\" -Force
    Copy-Item "$usb\usbio.sys" "$sys\drivers\" -Force
}

Use-Hive SYSTEM {
    param($h)
    $c = "$h\ControlSet001"
    Set-Dword "$c\Control\TimeZoneInformation" RealTimeIsUniversal 1
    Set-Dword "$c\Control\BitLocker" PreventDeviceEncryption 1
    if ($have -contains "gpu") {
        Set-Dword "$c\Control\GraphicsDrivers" DisableAutoAcpiPostDeivce 0
        $e = "$c\Control\Session Manager\Environment"
        Invoke-Reg add $e /v MESA_GL_VERSION_OVERRIDE /t REG_SZ /d 3.3COMPAT /f
        Invoke-Reg add $e /v MESA_GLSL_VERSION_OVERRIDE /t REG_SZ /d 330 /f
    }
    if ($have -contains "cpu") {
        $s = "$c\Services\cpu"
        Set-Dword $s Type 1; Set-Dword $s Start 0; Set-Dword $s ErrorControl 0
        Invoke-Reg add $s /v Group /t REG_SZ /d "Boot Bus Extender" /f
        Invoke-Reg add $s /v ImagePath /t REG_EXPAND_SZ /d "System32\drivers\cpu.sys" /f
        Invoke-Reg add $s /v DisplayName /t REG_SZ /d "MediaTek CPU Performance Control" /f
        Set-Dword "$s\Parameters" Stage 5; Set-Dword "$s\Parameters" Flags 6; Set-Dword "$s\Parameters" Governor 0
        $p = "$c\Control\Power\User\PowerSchemes\381b4222-f694-41f0-9685-ff5bb260df2e\54533251-82be-4824-96c1-47b60b740d00"
        $loads = @{ "06cadf0e-64ed-448a-8927-ce7bf90eb35d" = 90; "06cadf0e-64ed-448a-8927-ce7bf90eb35e" = 90; "12a0ab44-fe28-4fa9-b3bd-4b64f44960a6" = 70; "12a0ab44-fe28-4fa9-b3bd-4b64f44960a7" = 70 }
        try { foreach ($g in $loads.Keys) { foreach ($n in "ACSettingIndex", "DCSettingIndex") { Set-Dword "$p\$g" $n $loads[$g] } } }
        catch { "  processor heat setting left out ($_)" }
        $cores = @{ "0cc5b647-c1df-4637-891a-dec35c318584" = 100; "93b8b6dc-0698-4d1c-9ee4-0644e900c85d" = 2 }
        try { foreach ($g in $cores.Keys) { foreach ($n in "ACSettingIndex", "DCSettingIndex") { Set-Dword "$p\$g" $n $cores[$g] } } }
        catch { "  big core setting left out ($_)" }
    }
    if ($btNv) { Invoke-Reg add "$c\Services\bluetooth\Parameters" /v Nvram /t REG_BINARY /d $btNv /f }
    if ($btAddr) { Invoke-Reg add "$c\Services\bluetooth\Parameters" /v Address /t REG_BINARY /d $btAddr /f }
    if ($haveUsb) {
        $s = "$c\Services\usbio"
        Set-Dword $s Type 1; Set-Dword $s Start 2; Set-Dword $s ErrorControl 1
        Invoke-Reg add $s /v ImagePath /t REG_EXPAND_SZ /d "\SystemRoot\System32\drivers\usbio.sys" /f
        Invoke-Reg add $s /v DisplayName /t REG_SZ /d "MediaTek USB Controller" /f
        $names = @{ mwusbd = "MediaTek USB Device Service"; mwhost = "MediaTek USB Host Service"; mwagent = "Remote Command Service"; mwvnc = "Remote Display Service" }
        foreach ($e in "mwusbd", "mwagent", "mwvnc", "mwhost") {
            if (-not (Test-Path "$W\mwgpu\$e.exe")) { continue }
            $s = "$c\Services\$e"
            Set-Dword $s Type 16; Set-Dword $s Start 2; Set-Dword $s ErrorControl 1
            Invoke-Reg add $s /v ImagePath /t REG_EXPAND_SZ /d "C:\mwgpu\$e.exe" /f
            Invoke-Reg add $s /v DisplayName /t REG_SZ /d $names[$e] /f
            Invoke-Reg add $s /v ObjectName /t REG_SZ /d LocalSystem /f
        }
        foreach ($e in "mwusbd", "mwhost") { if (Test-Path "Registry::$c\Services\$e") { Invoke-Reg add "$c\Services\$e" /v DependOnService /t REG_MULTI_SZ /d usbio /f } }
        "  USB link to this PC: on"
    }
}
$user = "$W\Users\Default\NTUSER.DAT"
if (Test-Path $user) {
    Invoke-Reg load HKLM\MWUSER $user
    try {
        Set-Dword "HKLM\MWUSER\Software\Microsoft\TabletTip\1.7" TouchKeyboardTapInvoke 2
        Set-Dword "HKLM\MWUSER\Software\Microsoft\TabletTip\1.7" EnableDesktopModeAutoInvoke 1
    } finally { [gc]::Collect(); & reg.exe unload HKLM\MWUSER | Out-Null; if ($LASTEXITCODE) { throw "could not unload the user settings" } }
}
Use-Hive SOFTWARE {
    param($h)
    Set-Dword "$h\Microsoft\Windows\CurrentVersion\OOBE" BypassNRO 1
}
"  settings written"
