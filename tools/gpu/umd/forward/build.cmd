@echo off
setlocal
set S=%~dp0
set O=%~dp0..\..\..\..\build-out\forward
if not exist "%O%" mkdir "%O%"
cd /d "%O%"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat" amd64_arm64 >nul 2>nul
cl /nologo /c /Foa.obj "%S%empty.c" || exit /b 1
cl /nologo /c /arm64EC /Fox.obj "%S%empty.c" || exit /b 1
call :one umd MwGpuUmd || exit /b 1
call :one gl MwGpuGl || exit /b 1
exit /b 0
:one
lib /nologo /machine:arm64ec "/def:%S%%1-x64.def" /out:x.lib /ignore:4104 || exit /b 1
lib /nologo /machine:arm64 "/def:%S%%1-arm64.def" /out:a.lib /ignore:4104 || exit /b 1
link /nologo /dll /noentry /machine:arm64x "/def:%S%%1-x64.def" "/defArm64Native:%S%%1-arm64.def" x.obj a.obj /out:%2.dll x.lib a.lib || exit /b 1
exit /b 0
