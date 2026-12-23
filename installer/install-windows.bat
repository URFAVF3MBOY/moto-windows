@echo off
setlocal EnableExtensions EnableDelayedExpansion
title moto-windows installer (cancunn)

net session >nul 2>&1
if errorlevel 1 (
  echo This script must be run as Administrator. Right-click it ^> Run as administrator.
  pause & exit /b 1
)

set "HERE=%~dp0"
set "DRIVERS=%HERE%drivers"
set "PHONE=%HERE%phone"
set "REMOTE=/data/local/tmp/mw"

set "ADB=adb"
if exist "%HERE%platform-tools\adb.exe" set "ADB=%HERE%platform-tools\adb.exe"

set "CHOICE=%~1"
if defined CHOICE goto :dispatch

:menu
echo.
echo  moto-windows installer
echo  ----------------------
echo   1  Make room for Windows (shrink Android)
echo   2  Install Windows
echo   3  USB drive off
echo   Q  Quit
echo.
set "CHOICE="
set /p "CHOICE=Choose: "
:dispatch
if "%CHOICE%"=="1" ( call :repartition & goto :menu_again )
if "%CHOICE%"=="2" ( call :install "%~2" "%~3" & goto :menu_again )
if "%CHOICE%"=="3" ( call :usb_off & goto :menu_again )
if /i "%CHOICE%"=="Q" exit /b 0
echo Unknown choice.
:menu_again
if not "%~1"=="" exit /b %errorlevel%
goto :menu

:repartition
call :need_adb || exit /b 1
call :need_root || exit /b 1
call :push_tools || exit /b 1

"%ADB%" shell "su -c 'sh %REMOTE%/winmsc.sh info'" 2>nul | findstr /b "Windows area" && (
  echo There already is a Windows area. Step 1 only makes it bigger.
)
echo.
"%ADB%" shell "df -h /data | tail -1"
echo.
echo How much space should ANDROID keep (GiB)? The rest goes to Windows.
echo Example on a 128 GB phone: 48 = Android 48 GiB, Windows about 63 GiB.
set "GIB="
set /p "GIB=Android size in GiB: "
echo %GIB%| findstr /r "^[0-9][0-9]*$" >nul || ( echo Not a number. & exit /b 1 )
echo.
echo Keep Android's data? K = keep (needs the mrow kernel with the f2fs resize patch, slow)
echo                      W = wipe (fast; Android is reset, so back up first)
choice /c KW /m "Keep or wipe"
set "MODE="
if errorlevel 2 set "MODE=--wipe"

echo.
echo --- Dry run (nothing is changed) ---
"%ADB%" shell "su -c 'sh %REMOTE%/repartition.sh %GIB% %MODE%'"
if errorlevel 1 ( echo Dry run refused this - nothing changed. & exit /b 1 )

echo.
echo BEFORE YOU CONTINUE: back up your photos and files. Keep the phone plugged in and do not use it.
if defined MODE echo WIPE MODE: everything in Android's internal storage will be erased.
choice /c YN /m "Shrink Android to %GIB% GiB now"
if errorlevel 2 ( echo Cancelled - nothing changed. & exit /b 1 )

"%ADB%" shell "su -c 'sh %REMOTE%/repartition.sh %GIB% %MODE% --apply'"
if errorlevel 1 ( echo *** Stopped. Read the message above. *** & exit /b 1 )

echo.
echo Saving the old GPT to this PC (gpt-backup\)...
if not exist "%HERE%gpt-backup" mkdir "%HERE%gpt-backup"
"%ADB%" pull %REMOTE%/backup/gpt-head.bin "%HERE%gpt-backup\gpt-head.bin" >nul
"%ADB%" pull %REMOTE%/backup/gpt-tail.bin "%HERE%gpt-backup\gpt-tail.bin" >nul
if defined MODE (
  echo.
  echo Now erase Android's data so it is formatted at the new size:
  echo   1. the phone reboots to the bootloader, then to fastbootd
  echo   2. fastboot erase userdata, fastboot erase metadata, reboot
  choice /c YN /m "Do that now"
  if errorlevel 2 exit /b 0
  "%ADB%" reboot bootloader

  fastboot reboot fastboot || ( echo fastboot failed - finish these steps by hand. & exit /b 1 )
  echo Waiting for fastbootd...
  timeout /t 15 >nul
  fastboot erase userdata || exit /b 1
  fastboot erase metadata || exit /b 1
  fastboot reboot
  echo After Android's setup: root it again, enable USB debugging, then run step 2.
  exit /b 0
)
choice /c YN /m "Reboot the phone now (needed before step 2)"
if errorlevel 2 exit /b 0
"%ADB%" reboot
echo After it boots, run step 2.
exit /b 0

:install
set "IMAGE=%~1"
set "INDEX=%~2"

if not defined IMAGE set /p "IMAGE=Path to install.esd or install.wim: "
set "IMAGE=%IMAGE:"=%"
if not exist "%IMAGE%" ( echo Image not found: "%IMAGE%" & exit /b 1 )
if not defined INDEX (
  echo.
  dism /English /Get-ImageInfo /ImageFile:"%IMAGE%" | findstr /c:"Index" /c:"Name"
  echo.
  set /p "INDEX=Index to install: "
)

call :need_adb || exit /b 1
call :need_root || exit /b 1
call :push_tools || exit /b 1
"%ADB%" shell "su -c 'sh %REMOTE%/winmsc.sh info'" || ( echo Run step 1 and reboot first. & exit /b 1 )

echo.
echo Turning on the USB drive (adb reconnects)...
"%ADB%" shell "su -c 'setsid sh %REMOTE%/winmsc.sh start > %REMOTE%/winmsc.log 2>&1 < /dev/null &'"
call :find_disk || exit /b 1
echo Windows area = disk %DISK% (%DISKGB% GB, 4 KiB sectors)

call :free_letter ESP || exit /b 1
call :free_letter WIN W || exit /b 1
echo.
echo About to ERASE disk %DISK% (the phone's Windows area, %DISKGB% GB) and install index %INDEX% of
echo "%IMAGE%".
if "%MW_YES%"=="1" ( echo Continue: yes ^(MW_YES^) & goto :install_go )
choice /c YN /m "Continue"
if errorlevel 2 ( call :usb_off & exit /b 1 )
:install_go

echo [1/5] Partitioning (ESPMOTO 512 MB FAT32 + WINMOTO NTFS)...
set "DP=%TEMP%\mw-diskpart.txt"
(
  echo select disk %DISK%
  echo clean
  echo convert gpt
  echo create partition efi size=512
  echo format quick fs=fat32 label=ESPMOTO
  echo assign letter=%ESP%
  echo create partition primary
  echo format quick fs=ntfs label=WINMOTO
  echo assign letter=%WIN%
) > "%DP%"
diskpart /s "%DP%" || goto :fail
if not exist %WIN%:\ goto :fail

echo [2/5] Applying the image (takes a while)...
dism /Apply-Image /ImageFile:"%IMAGE%" /Index:%INDEX% /ApplyDir:%WIN%:\ || goto :fail

echo [3/5] Drivers...
set "HAVE_DRV="
if exist "%DRIVERS%\" for /r "%DRIVERS%" %%F in (*.inf) do set "HAVE_DRV=1"
if defined HAVE_DRV (
  dism /Image:%WIN%:\ /Add-Driver /Driver:"%DRIVERS%" /Recurse /ForceUnsigned || goto :fail
) else (
  echo   No .inf files in "%DRIVERS%" - Windows will not find its disk without MwUfs.
  goto :fail
)

echo [4/5] Boot files...
bcdboot %WIN%:\Windows /s %ESP%: /f UEFI || goto :fail

echo [5/5] Test signing...
set "BCD=%ESP%:\EFI\Microsoft\Boot\BCD"
bcdedit /store "%BCD%" /set {default} testsigning on       || goto :fail
bcdedit /store "%BCD%" /set {default} nointegritychecks on || goto :fail
bcdedit /store "%BCD%" /set {default} recoveryenabled no   || goto :fail
bcdedit /store "%BCD%" /enum {default} | findstr /i "testsigning nointegritychecks"
reg load HKLM\MWSYS "%WIN%:\Windows\System32\config\SYSTEM" >nul || goto :fail
reg add "HKLM\MWSYS\ControlSet001\Control\TimeZoneInformation" /v RealTimeIsUniversal /t REG_DWORD /d 1 /f >nul
reg unload HKLM\MWSYS >nul

call :usb_off
echo.
echo Done. Boot Windows from Android with the UEFI (reboot-uefi), it starts Windows from the area.
exit /b 0

:fail
echo *** FAILED (errorlevel %errorlevel%). Later steps were not run. The USB drive is still on;
echo     run step 3 to turn it off. ***
exit /b 1

:usb_off
for %%L in (%ESP% %WIN%) do if exist %%L:\ mountvol %%L: /p >nul 2>&1
call :need_adb || exit /b 1
"%ADB%" shell "su -c 'setsid sh %REMOTE%/winmsc.sh stop > %REMOTE%/winmsc.log 2>&1 < /dev/null &'"
echo USB drive off (adb reconnects in a few seconds).
timeout /t 8 >nul
"%ADB%" wait-for-device
exit /b 0

:need_adb
"%ADB%" version >nul 2>&1 || ( echo adb not found. Install platform-tools or put them in "%HERE%platform-tools". & exit /b 1 )
"%ADB%" get-state 2>nul | findstr /x "device" >nul || ( echo No phone on adb. Plug it in and allow USB debugging. & exit /b 1 )
exit /b 0

:need_root
"%ADB%" shell "su -c id" 2>nul | findstr "uid=0" >nul || ( echo Root not available: allow Shell in Magisk's Superuser list and retry. & exit /b 1 )
exit /b 0

:push_tools
if not exist "%PHONE%\winmsc.sh" ( echo Missing "%PHONE%" - incomplete installer folder. & exit /b 1 )
"%ADB%" shell "mkdir -p %REMOTE%" >nul
"%ADB%" push "%PHONE%\." %REMOTE%/ >nul || ( echo adb push failed. & exit /b 1 )
"%ADB%" shell "chmod 755 %REMOTE%/gptshrink %REMOTE%/loop4k %REMOTE%/f2fs_resize" >nul
exit /b 0

:find_disk
set "DISK=" & set "DISKGB="
for /l %%T in (1,1,30) do if not defined DISK (
  timeout /t 2 >nul
  for /f "tokens=1,2" %%A in ('powershell -NoProfile -Command "Get-Disk | Where-Object { $_.FriendlyName -like '*File-Stor*' -and $_.LogicalSectorSize -eq 4096 } | Select-Object -First 1 | ForEach-Object { '{0} {1}' -f $_.Number, [math]::Round($_.Size / 1e9) }"') do (
    set "DISK=%%A" & set "DISKGB=%%B"
  )
)
if not defined DISK ( echo The phone's USB drive did not show up. See %REMOTE%/winmsc.log on the phone. & exit /b 1 )
if "%DISK%"=="0" ( echo Disk 0 is this PC's system disk - refusing. & exit /b 1 )
exit /b 0

:free_letter
set "%1="
for /f %%L in ('powershell -NoProfile -Command "$used = (Get-PSDrive -PSProvider FileSystem).Name; $pref = '%2'; if ($pref -and $used -notcontains $pref) { $pref } else { [char[]](83..90) | ForEach-Object { [string]$_ } | Where-Object { $used -notcontains $_ -and $_ -ne $env:WINLET } | Select-Object -First 1 }"') do set "%1=%%L"
if not defined %1 ( echo No free drive letter. & exit /b 1 )
set "WINLET=!%1!"
exit /b 0
