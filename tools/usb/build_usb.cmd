@echo off
set S=%~dp0
set O=%~dp0..\..\build-out\usb
if not exist %O% mkdir %O%
cd /d %O%
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat" amd64_arm64 >nul
cl /nologo /O2 /W3 /D_CRT_SECURE_NO_WARNINGS %S%mwusbd.c /Fe:mwusbd.exe || exit /b 1
cl /nologo /O2 /W3 /D_CRT_SECURE_NO_WARNINGS %S%mwagent.c /Fe:mwagent.exe || exit /b 1
cl /nologo /O2 /W3 /D_CRT_SECURE_NO_WARNINGS %S%mwvnc.c /Fe:mwvnc.exe || exit /b 1
cl /nologo /O2 /W3 /D_CRT_SECURE_NO_WARNINGS %S%mwlog.c /Fe:mwlog.exe || exit /b 1
cl /nologo /O2 /W3 /D_CRT_SECURE_NO_WARNINGS %S%mwhost.c /Fe:mwhost.exe || exit /b 1
cl /nologo /O2 /W3 /D_CRT_SECURE_NO_WARNINGS %S%mwnet.c /Fe:mwnet.exe || exit /b 1
endlocal
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat" amd64 >nul
cl /nologo /O2 /W3 /D_CRT_SECURE_NO_WARNINGS %S%mwusb-pc.c /Fe:mwusb-pc.exe || exit /b 1
cl /nologo /O2 /W3 /D_CRT_SECURE_NO_WARNINGS %S%mwnet.c /Fe:mwnet-pc.exe || exit /b 1
endlocal
echo built %O%\mwusbd.exe %O%\mwusb-pc.exe
