@echo off
set O=X:\mwinfo.txt
echo mwgpu.cmd start > %O%
wpeinit
echo wpeinit done >> %O%
ping -n 16 127.0.0.1 >nul
if exist X:\Windows\System32\drivers\test_usc.exe X:\Windows\System32\drivers\test_usc.exe X:\Windows\System32\drivers\libusc.so >> %O% 2>&1
echo andload exit %errorlevel% >> %O%
set D=X:\Windows\System32\drivers
pushd %D%
set PVR_VK_DIR=%D%
set PVR_VK_LOG=%D%\pvr_vk.log
set VKFILL_ICD=%D%\pvr_vk.dll
set ANDLOAD_ICD=%D%\pvr_vk.dll
if exist vkfill.exe vkfill.exe fill.spv >> %O% 2>&1
echo icd fill exit %errorlevel% >> %O%
if exist vkcopy.exe vkcopy.exe >> %O% 2>&1
echo icd copy exit %errorlevel% >> %O%
if exist vktri.exe vktri.exe >> %O% 2>&1
echo icd tri exit %errorlevel% >> %O%
type pvr_vk.log >> %O% 2>&1
echo andload vk exit >> %O%
popd
dir X:\Windows\System32\drivers\kmttest.exe >> %O% 2>&1
if exist X:\Windows\System32\drivers\kmttest.exe X:\Windows\System32\drivers\kmttest.exe >> %O% 2>&1
echo kmttest exit %errorlevel% >> %O%
if exist X:\Windows\System32\drivers\mwjob2.bin X:\Windows\System32\drivers\kmttest.exe job X:\Windows\System32\drivers\mwjob2.bin >> %O% 2>&1
echo kmttest job exit %errorlevel% >> %O%
if exist X:\Windows\System32\drivers\mwcopy.bin X:\Windows\System32\drivers\kmttest.exe job X:\Windows\System32\drivers\mwcopy.bin >> %O% 2>&1
echo kmttest copy exit %errorlevel% >> %O%
if exist X:\Windows\System32\drivers\mwtri.bin X:\Windows\System32\drivers\kmttest.exe job X:\Windows\System32\drivers\mwtri.bin >> %O% 2>&1
echo kmttest triangle exit %errorlevel% >> %O%
if exist X:\Windows\System32\drivers\mwheavy.bin X:\Windows\System32\drivers\kmttest.exe job X:\Windows\System32\drivers\mwheavy.bin >> %O% 2>&1
echo kmttest heavy exit %errorlevel% >> %O%
ping -n 4 127.0.0.1 >nul
dir X:\MwGpuTrace.etl >> %O% 2>&1
(echo san policy=OnlineAll& echo select volume 0& echo online volume noerr& echo assign letter=W noerr& echo list volume)> X:\dp.txt
diskpart /s X:\dp.txt >> %O% 2>&1
set W=
for %%d in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do if exist %%d:\Windows\System32\config\SYSTEM set W=%%d
echo windows volume: %W% >> %O%
if "%W%"=="" goto end
mkdir %W%:\mwgpu 2>nul
copy /y X:\MwGpuTrace.etl %W%:\mwgpu\MwGpuTrace.etl >> %O% 2>&1
copy /y %O% %W%:\mwgpu\mwinfo.txt >nul 2>&1
:end
echo rebooting >> %O%
ping -n 8 127.0.0.1 >nul
wpeutil reboot
