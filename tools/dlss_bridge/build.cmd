@echo off
rem tools\dlss_bridge\build.cmd [NGX SDK folder] [Vulkan headers folder]
rem Builds build\dlss\kfl_dlss.dll (runtime/nvn/vulkan/dlss_bridge.h) with MSVC and copies NVIDIA's nvngx_dlss.dll
rem next to it. Both go next to ForgottenLandRecomp.exe to enable DLSS. The SDK (github.com/NVIDIA/DLSS: include\,
rem lib\Windows_x86_64\x64\nvsdk_ngx_s.lib, lib\Windows_x86_64\rel\nvngx_dlss.dll) is not part of the repository.
setlocal
set "ROOT=%~dp0..\.."
set "SDK=%~1"
if "%SDK%"=="" set "SDK=%DLSS_SDK%"
set "VKINC=%~2"
if "%VKINC%"=="" if defined VULKAN_SDK set "VKINC=%VULKAN_SDK%\Include"
set "OUT=%ROOT%\build\dlss"
if "%SDK%"=="" (echo Pass the NGX SDK folder as argument 1 or set DLSS_SDK. & exit /b 1)
if "%VKINC%"=="" (echo Pass the Vulkan headers folder as argument 2 or set VULKAN_SDK. & exit /b 1)
if not exist "%SDK%\include\nvsdk_ngx_vk.h" (echo No NGX SDK in "%SDK%" & exit /b 1)
if not exist "%VKINC%\vulkan\vulkan.h" (echo No Vulkan headers in "%VKINC%" & exit /b 1)

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VS="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if "%VS%"=="" (echo No Visual Studio C++ build tools found & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul || exit /b 1

rem (only the Vulkan headers: the rest of MSYS2's include folder would shadow MSVC's C library)
if not exist "%OUT%\include" mkdir "%OUT%\include"
xcopy /E /I /Q /Y "%VKINC%\vulkan" "%OUT%\include\vulkan" >nul || exit /b 1
xcopy /E /I /Q /Y "%VKINC%\vk_video" "%OUT%\include\vk_video" >nul || exit /b 1

cl /nologo /O2 /MT /EHsc /std:c++17 /W3 /LD /I"%ROOT%\runtime" /I"%OUT%\include" /I"%SDK%\include" ^
   "%~dp0kfl_dlss.cpp" /Fo"%OUT%\\" /Fe"%OUT%\kfl_dlss.dll" ^
   /link "%SDK%\lib\Windows_x86_64\x64\nvsdk_ngx_s.lib" advapi32.lib user32.lib shell32.lib ole32.lib version.lib || exit /b 1
copy /Y "%SDK%\lib\Windows_x86_64\rel\nvngx_dlss.dll" "%OUT%\" >nul || exit /b 1
echo Built "%OUT%\kfl_dlss.dll" and copied nvngx_dlss.dll
