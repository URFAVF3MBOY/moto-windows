@echo off
color 1F
mode con: cols=60 lines=80
set O=X:\mwinfo.txt
echo starting devices (wpeinit)...
wpeinit
ping -n 6 127.0.0.1 >nul

echo ===== cpus ===== > %O%
echo NUMBER_OF_PROCESSORS=%NUMBER_OF_PROCESSORS% >> %O%
wmic cpu get NumberOfCores,NumberOfLogicalProcessors,CurrentClockSpeed >> %O% 2>&1
echo ===== disks ===== >> %O%
echo list disk> X:\dp.txt
diskpart /s X:\dp.txt >> %O% 2>&1
echo ===== UFS device ===== >> %O%
pnputil /enum-devices /instanceid "ACPI\MWUF0001\0" /drivers >> %O% 2>&1
pnputil /enum-devices /instanceid "ACPI\MWUF0001\0" /properties >> %O% 2>&1
echo ===== problem devices ===== >> %O%
pnputil /enum-devices /problem >> %O% 2>&1
echo ===== registry ===== >> %O%
reg query HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\MWUF0001\0 /s >> %O% 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Services\storufs /s >> %O% 2>&1
echo ===== events ===== >> %O%
wevtutil qe System /rd:true /c:40 /f:text >> %O% 2>&1
echo ===== setupapi.dev.log ===== >> %O%
type X:\Windows\INF\setupapi.dev.log >> %O% 2>&1
echo ===== end ===== >> %O%

type %O% | more
