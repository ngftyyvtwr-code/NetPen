@echo off
rem Build NetPen with cl/link directly (explicit WDK paths, no WDK project system).
rem Usage: scripts\build-cmd.cmd [EWDK root]   default G:\
setlocal
set EWDK=%1
if "%EWDK%"=="" set EWDK=G:\
set SRC=%~dp0..
set OUT=%SRC%\build\Release
set KITS=%EWDK%Program Files\Windows Kits\10
set INC=%KITS%\Include\10.0.26100.0
set LIBP=%KITS%\Lib\10.0.26100.0
set MSVC=%EWDK%Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207
set WDV=E:\Dev\NetPenBuild\third_party\WinDivert\WinDivert-2.2.2-A

call "%EWDK%BuildEnv\SetupBuildEnv.cmd" amd64
if errorlevel 1 exit /b 1

set INCLUDE=%INC%\km;%INC%\km\crt;%INC%\shared;%KITS%\Include\wdf\kmdf\1.15;%MSVC%\include;%INC%\um;%INC%\ucrt
set LIB=%LIBP%\km\x64;%KITS%\Lib\wdf\kmdf\x64\1.15;%MSVC%\lib\x64;%LIBP%\um\x64;%LIBP%\ucrt\x64

if not exist "%OUT%\obj" mkdir "%OUT%\obj"
if not exist "%OUT%\driver" mkdir "%OUT%\driver"

echo === Compile driver ===
set CFLAGS=/nologo /c /kernel /W3 /utf-8 /D_AMD64_ /DPOOL_NX_OPTIN=1 /DWINVER=0x0A00 /D_WIN32_WINNT=0x0A00 /I"%SRC%\shared" /I"%SRC%\driver\src"
for %%F in (DriverEntry Callout State) do (
  cl %CFLAGS% /Fo"%OUT%\obj\%%F.obj" "%SRC%\driver\src\%%F.c" || exit /b 1
)

echo === Link NetPen.sys ===
rem KMDF 驱动必须从 WdfDriverEntry.lib 的 FxDriverEntry 进入，框架才会绑定 WdfFunctions/WdfDriverGlobals；
rem 用 /ENTRY:DriverEntry 会跳过绑定，加载后一调 Wdf* 就崩。
rem /INTEGRITYCHECK：设置 IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY。PsSetCreateProcessNotifyRoutineEx
rem 要求回调所在镜像带此标志，否则返回 STATUS_ACCESS_DENIED（sc start 显示 5 拒绝访问）。
link /nologo /DRIVER /SUBSYSTEM:NATIVE /ENTRY:FxDriverEntry /INTEGRITYCHECK /MACHINE:X64 /OUT:"%OUT%\driver\NetPen.sys" "%OUT%\obj\DriverEntry.obj" "%OUT%\obj\Callout.obj" "%OUT%\obj\State.obj" fwpkclnt.lib wdmsec.lib ntoskrnl.lib hal.lib wmilib.lib wdfdriverentry.lib wdfldr.lib bufferoverflowfastfailk.lib || exit /b 1

echo === Build NetPenCtl ===
cl /nologo /W3 /MT /utf-8 /EHsc /DUNICODE /D_UNICODE /I"%SRC%\shared" "%SRC%\service\src\NetPenCtl.cpp" /Fo"%OUT%\obj\NetPenCtl.obj" /Fe"%OUT%\NetPenCtl.exe" /link fwpuclnt.lib ws2_32.lib legacy_stdio_definitions.lib kernel32.lib || exit /b 1

echo === Build NetPenRelay ===
rem C++ STL 需要纯用户态 INCLUDE（全局 INCLUDE 以 km\crt 开头，会和 MSVC STL 冲突）。
setlocal
set INCLUDE=%INC%\um;%INC%\ucrt;%INC%\shared;%MSVC%\include
set LIB=%LIBP%\um\x64;%LIBP%\ucrt\x64;%MSVC%\lib\x64
cl /nologo /W3 /MT /utf-8 /EHsc /std:c++17 /DUNICODE /D_UNICODE /I"%SRC%\shared" /I"%WDV%\include" "%SRC%\relay\src\NetPenRelay.cpp" /Fo"%OUT%\obj\NetPenRelay.obj" /Fe"%OUT%\NetPenRelay.exe" /link "%WDV%\x64\WinDivert.lib" ws2_32.lib iphlpapi.lib advapi32.lib legacy_stdio_definitions.lib kernel32.lib
set RELAY_ERR=%ERRORLEVEL%
endlocal & set RELAY_ERR=%RELAY_ERR%
if not "%RELAY_ERR%"=="0" exit /b 1
if exist "%WDV%\x64\WinDivert.dll" copy /y "%WDV%\x64\WinDivert.dll" "%OUT%\" >nul
if exist "%WDV%\x64\WinDivert64.sys" copy /y "%WDV%\x64\WinDivert64.sys" "%OUT%\" >nul

echo === Build NetPenTray ===
setlocal
set INCLUDE=%INC%\um;%INC%\ucrt;%INC%\shared;%MSVC%\include
set LIB=%LIBP%\um\x64;%LIBP%\ucrt\x64;%MSVC%\lib\x64
cl /nologo /W3 /MT /utf-8 /EHsc /std:c++17 /DUNICODE /D_UNICODE "%SRC%\tray\src\NetPenTray.cpp" /Fo"%OUT%\obj\NetPenTray.obj" /Fe"%OUT%\NetPenTray.exe" /link /SUBSYSTEM:WINDOWS shell32.lib user32.lib
set TRAY_ERR=%ERRORLEVEL%
endlocal & set TRAY_ERR=%TRAY_ERR%
if not "%TRAY_ERR%"=="0" exit /b 1

echo === Build NetPenUI ===
setlocal
set INCLUDE=%INC%\um;%INC%\ucrt;%INC%\shared;%MSVC%\include
set LIB=%LIBP%\um\x64;%LIBP%\ucrt\x64;%MSVC%\lib\x64
cl /nologo /W3 /MT /utf-8 /EHsc /std:c++17 /DUNICODE /D_UNICODE "%SRC%\ui\src\NetPenUI.cpp" /Fo"%OUT%\obj\NetPenUI.obj" /Fe"%OUT%\NetPenUI.exe" /link ws2_32.lib advapi32.lib shell32.lib user32.lib
set UI_ERR=%ERRORLEVEL%
endlocal & set UI_ERR=%UI_ERR%
if not "%UI_ERR%"=="0" exit /b 1

echo === Build NetPenApp (native Win32 GUI) ===
setlocal
set INCLUDE=%INC%\um;%INC%\ucrt;%INC%\shared;%MSVC%\include
set LIB=%LIBP%\um\x64;%LIBP%\ucrt\x64;%MSVC%\lib\x64
cl /nologo /W3 /MT /utf-8 /EHsc /std:c++17 /DUNICODE /D_UNICODE "%SRC%\ui\src\NetPenApp.cpp" /Fo"%OUT%\obj\NetPenApp.obj" /Fe"%OUT%\NetPenApp.exe" /link /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup comctl32.lib advapi32.lib user32.lib gdi32.lib shell32.lib
set APP_ERR=%ERRORLEVEL%
endlocal & set APP_ERR=%APP_ERR%
if not "%APP_ERR%"=="0" exit /b 1

copy /y "%SRC%\driver\NetPen.inf" "%OUT%\driver\" >nul

echo === Generate .cat ===
if exist "%OUT%\driver\netpen.cat" del "%OUT%\driver\netpen.cat"
"%KITS%\bin\10.0.26100.0\x86\Inf2Cat.exe" /driver:"%OUT%\driver" /os:10_X64 /uselocaltime

if exist "%~dp0sign-test.ps1" (
  echo === Test sign ===
  rem EWDK 的 VS 环境会改写模块搜索路径，导致 Certificate provider 不可用；这里清掉再调 powershell。
  set "PSModulePath="
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0sign-test.ps1" -ReleaseDir "%OUT%"
)

echo.
echo === Done ===
dir /b "%OUT%\driver"
endlocal
