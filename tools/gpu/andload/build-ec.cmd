@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat" amd64_arm64 >nul 2>nul
set S=%~dp0
if not exist %~dp0..\..\..\build-out\andload-ec mkdir %~dp0..\..\..\build-out\andload-ec
cd /d %~dp0..\..\..\build-out\andload-ec
set I=/I. /I%~dp0..\..\..\build-out\andload\inc
set LIB=%VCToolsInstallDir%lib\arm64ec;%LIB%
python -c "import re,sys;s=open(sys.argv[1]).read();s=re.sub(r'((?:EXPORT|IMPORT)\s+)(\w+)',r'\1|#\2|',s);s=re.sub(r'(?m)^(\w+)( PROC)',r'|#\1|\2',s);s=re.sub(r'(VATHUNK )(\w+), (\w+),',r'\1|#\2|, |#\3|,',s);s=s.replace('b andl_unimpl_c','b |#andl_unimpl_c|');open('abi_ec.asm','w').write(s)" %S%abi_arm64.asm
python %S%gen_x64calls.py ..\andload\inc\vulkan\vulkan_core.h x64calls.h || exit /b 1
armasm64 -nologo -machine ARM64EC abi_ec.asm -o abi_ec.obj || exit /b 1
set C=cl /nologo /arm64EC /O1 /W3 /D_CRT_SECURE_NO_WARNINGS %I%
set K=/link /machine:arm64ec softintrin.lib
%C% /MP /LD %S%pvr_vk.c %S%pvr_wsi.c %S%elfload.c %S%os_win.c %S%bionic_shim.c %S%posix_shim.c %S%srvemu.c %S%srvemu_fake.c %S%srvemu_kmt.c abi_ec.obj user32.lib gdi32.lib dxguid.lib /Fe:pvr_vkx.dll %K% /MAP:pvr_vkx.map || exit /b 1
