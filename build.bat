@echo off
rem Yoink For Windows (Win32 C++17) 构建脚本
rem 依赖：Visual Studio 2022 BuildTools (MSVC x64) + Windows SDK 10.0.26100.0
rem 用途：编译 src 下源码与 app.rc/app.manifest，生成 YoinkForWindows.exe
rem 运行：直接双击或在工程根目录执行 build.bat
setlocal
set "VC=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207"
set "SDK=C:\Program Files (x86)\Windows Kits\10"
set "SDKVER=10.0.26100.0"
set "INCLUDE=%VC%\include;%SDK%\Include\%SDKVER%\ucrt;%SDK%\Include\%SDKVER%\shared;%SDK%\Include\%SDKVER%\um;%SDK%\Include\%SDKVER%\winrt"
set "LIB=%VC%\lib\x64;%SDK%\Lib\%SDKVER%\ucrt\x64;%SDK%\Lib\%SDKVER%\um\x64"
cd /d "%~dp0"
"%SDK%\bin\%SDKVER%\x64\rc.exe" /nologo /fo app.res app.rc
if errorlevel 1 exit /b 1
"%VC%\bin\Hostx64\x64\cl.exe" /nologo /std:c++17 /O1 /GL /MT /EHsc /utf-8 /W3 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0601 /D_CRT_SECURE_NO_WARNINGS /Fe:YoinkForWindows.exe src\app.cpp src\drag_watcher.cpp src\shelf_window.cpp src\settings_window.cpp src\thumbnail.cpp app.res /link /OPT:REF /OPT:ICF /LTCG /SUBSYSTEM:WINDOWS kernel32.lib user32.lib gdi32.lib shell32.lib ole32.lib comctl32.lib advapi32.lib uuid.lib gdiplus.lib dwmapi.lib
if errorlevel 1 exit /b 1
for %%F in (YoinkForWindows.exe) do echo EXE_SIZE=%%~zF bytes
