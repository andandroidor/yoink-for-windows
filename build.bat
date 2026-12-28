@echo off
rem Yoink For Windows (Win32 C++17) 构建脚本
rem 依赖：Visual Studio 2022 Build Tools（MSVC x64）+ Windows SDK
rem 通过 vswhere 自动探测 VS 路径，并自动选取最新 MSVC 工具集与 Windows SDK
rem 用途：编译 src 下源码与 app.rc/app.manifest，生成 YoinkForWindows.exe
rem 运行：直接双击或在工程根目录执行 build.bat
setlocal EnableExtensions

cd /d "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [ERROR] vswhere.exe not found: "%VSWHERE%"
    echo Install Visual Studio 2022 Build Tools with "Desktop development with C++".
    exit /b 1
)

set "VSINSTALL="
for /f "usebackq tokens=* delims=" %%I in (`"%VSWHERE%" -version 17 -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    if not defined VSINSTALL set "VSINSTALL=%%I"
)
if not defined VSINSTALL (
    echo [ERROR] Visual Studio 2022 with VC x64 tools was not found.
    exit /b 1
)

set "VCDIR=%VSINSTALL%\VC\Tools\MSVC"
set "MSVCVER="
for /f "delims=" %%V in ('dir /b /ad /o-n "%VCDIR%" 2^>nul') do (
    if not defined MSVCVER set "MSVCVER=%%V"
)
if not defined MSVCVER (
    echo [ERROR] No MSVC toolset found in: "%VCDIR%"
    exit /b 1
)
set "VC=%VCDIR%\%MSVCVER%"
if not exist "%VC%\bin\Hostx64\x64\cl.exe" (
    echo [ERROR] cl.exe not found: "%VC%\bin\Hostx64\x64\cl.exe"
    exit /b 1
)

set "SDK="
if exist "%ProgramFiles(x86)%\Windows Kits\10\Include" set "SDK=%ProgramFiles(x86)%\Windows Kits\10"
if not defined SDK if exist "%ProgramFiles%\Windows Kits\10\Include" set "SDK=%ProgramFiles%\Windows Kits\10"
if not defined SDK (
    echo [ERROR] Windows 10/11 SDK not found under Program Files.
    exit /b 1
)

set "SDKVER="
for /f "delims=" %%V in ('dir /b /ad /o-n "%SDK%\Include" 2^>nul') do (
    if not defined SDKVER set "SDKVER=%%V"
)
if not defined SDKVER (
    echo [ERROR] No Windows SDK version found in: "%SDK%\Include"
    exit /b 1
)
if not exist "%SDK%\bin\%SDKVER%\x64\rc.exe" (
    echo [ERROR] rc.exe not found: "%SDK%\bin\%SDKVER%\x64\rc.exe"
    exit /b 1
)

echo [INFO] VS Install: %VSINSTALL%
echo [INFO] MSVC: %MSVCVER%
echo [INFO] Windows SDK: %SDKVER%

rem 从 src\app.h 的 APP_VERSION 常量解析版本号，产物命名 YoinkForWindows-V<version>.exe
set "VER_RAW="
for /f "tokens=1,* delims==" %%A in ('findstr /c:"constexpr const char* APP_VERSION" "src\app.h"') do (
    if not defined VER_RAW set "VER_RAW=%%B"
)
set "APP_VERSION=%VER_RAW:"=%"
set "APP_VERSION=%APP_VERSION: =%"
set "APP_VERSION=%APP_VERSION:;=%"
if not defined APP_VERSION (
    echo [ERROR] Failed to parse APP_VERSION from src\app.h
    exit /b 1
)
set "EXE_NAME=YoinkForWindows-V%APP_VERSION%.exe"
echo [INFO] App Version: %APP_VERSION%
echo [INFO] Output: %EXE_NAME%

set "INCLUDE=%VC%\include;%SDK%\Include\%SDKVER%\ucrt;%SDK%\Include\%SDKVER%\shared;%SDK%\Include\%SDKVER%\um;%SDK%\Include\%SDKVER%\winrt"
set "LIB=%VC%\lib\x64;%SDK%\Lib\%SDKVER%\ucrt\x64;%SDK%\Lib\%SDKVER%\um\x64"
set "PATH=%VC%\bin\Hostx64\x64;%SDK%\bin\%SDKVER%\x64;%PATH%"

rc.exe /nologo /fo app.res app.rc
if errorlevel 1 exit /b 1

cl.exe /nologo /std:c++17 /O1 /GL /MT /EHsc /utf-8 /W3 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0601 /D_CRT_SECURE_NO_WARNINGS /Fe:%EXE_NAME% src\app.cpp src\drag_watcher.cpp src\i18n.cpp src\shelf_window.cpp src\settings_window.cpp src\thumbnail.cpp src\update_checker.cpp src\web_image.cpp app.res /link /OPT:REF /OPT:ICF /LTCG /SUBSYSTEM:WINDOWS kernel32.lib user32.lib gdi32.lib shell32.lib ole32.lib comctl32.lib advapi32.lib uuid.lib gdiplus.lib dwmapi.lib winhttp.lib
if errorlevel 1 exit /b 1

for %%F in (%EXE_NAME%) do echo EXE_SIZE=%%~zF bytes
