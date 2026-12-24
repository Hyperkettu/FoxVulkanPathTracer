@echo off
rem Builds FoxSpeech.exe: build.cmd <folder for the build> <folder for the program>. FoxSpeech.vcxproj runs it. Only what
rem changed is built; the first time takes minutes (ggml's hundreds of shaders).
setlocal
set "BUILD=%~1"
set "OUT=%~2"
if "%VSCMD_ARG_TGT_ARCH%"=="x64" if not "%VSINSTALLDIR%"=="" goto found
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo FoxSpeech: error: no Visual Studio with C++ found
    exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
:found
set "PATH=%VSINSTALLDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VSINSTALLDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
where cmake >nul 2>nul || (
    echo FoxSpeech: error: CMake is missing: add "C++ CMake tools for Windows" in the Visual Studio Installer
    exit /b 1
)
if not exist "%BUILD%\build.ninja" (
    cmake -S "%~dp0." -B "%BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=Release -Wno-dev "-DCMAKE_PREFIX_PATH=%VULKAN_SDK%" || exit /b 1
)
cmake --build "%BUILD%" --target FoxSpeech || exit /b 1
if not exist "%OUT%" mkdir "%OUT%"
copy /y "%BUILD%\FoxSpeech.exe" "%OUT%\FoxSpeech.exe" >nul || exit /b 1
