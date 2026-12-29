@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat" amd64_arm64 >nul 2>nul
cd /d %~dp0..\..\build-out
cl /nologo /O1 /W3 /MT /utf-8 /D_CRT_SECURE_NO_WARNINGS %~dp0mwtemp.c /Fe:mwtemp.exe /Fo:mwtemp.obj /link /subsystem:windows
