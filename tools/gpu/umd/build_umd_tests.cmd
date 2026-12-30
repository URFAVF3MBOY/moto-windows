@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat" amd64_arm64 >nul
set S=%~dp0
set O=%~dp0..\..\..\build-out
if not exist %O% mkdir %O%
cd /d %O%
set C=cl /nologo /O1 /W3 /D_CRT_SECURE_NO_WARNINGS
%C% %S%d3d11test.c /Fe:d3d11test.exe || exit /b 1
%C% %S%d3d11win.c /Fe:d3d11win.exe /link /subsystem:windows /entry:mainCRTStartup || exit /b 1
%C% %S%dbgrun.c /Fe:dbgrun.exe || exit /b 1
%C% %S%d3d11vid.c /Fe:d3d11vid.exe || exit /b 1
%C% %S%d3d11lvl.c /Fe:d3d11lvl.exe || exit /b 1
%C% %S%mfvid.c /Fe:mfvid.exe || exit /b 1
%C% %S%qdc.c /Fe:qdc.exe user32.lib advapi32.lib wtsapi32.lib || exit /b 1
echo built %O%\d3d11test.exe %O%\d3d11win.exe %O%\dbgrun.exe %O%\qdc.exe
