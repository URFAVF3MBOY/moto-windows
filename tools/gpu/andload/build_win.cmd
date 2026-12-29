@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat" amd64_arm64 >nul
set S=%~dp0
set O=%~dp0..\..\..\build-out\andload
if not exist %O% mkdir %O%
cd /d %O%
armasm64 -nologo %S%abi_arm64.asm -o abi_arm64.obj || exit /b 1
set C=cl /nologo /O1 /W3 /D_CRT_SECURE_NO_WARNINGS /Iinc
set L=%S%elfload.c %S%os_win.c %S%bionic_shim.c %S%posix_shim.c %S%srvemu.c %S%srvemu_fake.c %S%srvemu_kmt.c abi_arm64.obj
%C% %S%test_usc.c %S%tpidr_test.c %L% /Fe:test_usc.exe || exit /b 1
%C% /Dmain=vkfill_main /c %S%..\capture\vkfill.c /Fo:vkfill_andload.obj || exit /b 1
%C% /Dmain=vkcopy_main /c %S%..\capture\vkcopy.c /Fo:vkcopy_andload.obj || exit /b 1
%C% /Dmain=vktri_main /c %S%..\capture\vktri.c /Fo:vktri_andload.obj || exit /b 1
%C% %S%test_vk.c vkfill_andload.obj vkcopy_andload.obj vktri_andload.obj %L% /Fe:test_vk.exe /link /MAP:test_vk.map || exit /b 1
%C% /LD %S%pvr_vk.c %S%pvr_wsi.c %L% user32.lib gdi32.lib dxguid.lib /Fe:pvr_vk.dll /link /MAP:pvr_vk.map || exit /b 1
%C% %S%..\capture\vkfill.c /Fe:vkfill.exe || exit /b 1
%C% %S%..\capture\vkcopy.c /Fe:vkcopy.exe || exit /b 1
%C% %S%..\capture\vktri.c /Fe:vktri.exe || exit /b 1
%C% %S%..\capture\vkimg.c /Fe:vkimg.exe || exit /b 1
%C% %S%..\capture\vktimeline.c /Fe:vktimeline.exe || exit /b 1
%C% %S%..\capture\vkimport.c /Fe:vkimport.exe || exit /b 1
%C% %S%vkwin.c user32.lib gdi32.lib /Fe:vkwin.exe || exit /b 1
echo built %O%\test_usc.exe %O%\test_vk.exe %O%\pvr_vk.dll
