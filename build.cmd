@echo off
setlocal EnableExtensions DisableDelayedExpansion
cd /d "%~dp0" || exit /b 2
if /i "%~1"=="help" goto usage
if not "%~1"=="" if /i not "%~1"=="app" if /i not "%~1"=="web" if /i not "%~1"=="relay" if /i not "%~1"=="test" goto usage
if defined EWDK_ROOT if not defined EWDK set "EWDK=%EWDK_ROOT%"
if defined EWDK goto ewdk
if /i "%VSCMD_ARG_TGT_ARCH%"=="x64" goto ready
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "NPVS=%%i"
if not defined NPVS goto existing
call "%NPVS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 2
goto ready
:existing
where cl.exe >nul 2>&1 && goto ready
echo MSVC x64 not found. Use a VS x64 developer command prompt or set EWDK to a mounted EWDK root. 1>&2
exit /b 2
:ewdk
set "kits=%EWDK%\Program Files\Windows Kits\10"
set "vs=%EWDK%\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207"
set "sdk=10.0.26100.0"
set "inc=%kits%\Include\%sdk%"
set "libp=%kits%\Lib\%sdk%"
if not exist "%vs%\bin\Hostx64\x64\cl.exe" (echo Check EWDK root. Expected the 26100 EWDK. 1>&2 & exit /b 2)
set "PATH=%vs%\bin\Hostx64\x64;%kits%\bin\%sdk%\x64;%PATH%"
set "INCLUDE=%inc%\um;%inc%\ucrt;%inc%\shared;%vs%\include"
set "LIB=%libp%\um\x64;%libp%\ucrt\x64;%vs%\lib\x64"
:ready
set "FLAGS=/nologo /W3 /MT /utf-8 /EHsc /Brepro /std:c++17 /DUNICODE /D_UNICODE /O2 /FC /experimental:deterministic"
if not defined WDV set "WDV=%CD%\third_party\WinDivert"
if not exist bin mkdir bin
if /i "%~1"=="relay" goto relay
if /i "%~1"=="web" goto web
if /i "%~1"=="test" goto test
rc /nologo /fobin\app.res desktop\app.rc || exit /b 1
cl %FLAGS% "/d1trimfile:%CD%" "/pathmap:%CD%=." desktop\NetPenApp.cpp bin\app.res /Fobin\NetPenApp.obj /Febin\NetPenApp.exe /link /Brepro /MANIFEST:EMBED /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup comctl32.lib advapi32.lib user32.lib gdi32.lib shell32.lib winhttp.lib || exit /b 1
if /i "%~1"=="app" exit /b 0
:web
rc /nologo /dNETPEN_WEB /fobin\web.res shared\version.rc || exit /b 1
cl %FLAGS% "/d1trimfile:%CD%" "/pathmap:%CD%=." web\NetPenUI.cpp bin\web.res /Fobin\NetPenUI.obj /Febin\NetPenUI.exe /link /Brepro ws2_32.lib advapi32.lib shell32.lib user32.lib || exit /b 1
if /i "%~1"=="web" exit /b 0
:relay
rc /nologo /dNETPEN_RELAY /fobin\relay.res shared\version.rc || exit /b 1
for %%f in ("include\windivert.h" "x64\WinDivert.lib" "x64\WinDivert.dll") do if not exist "%WDV%\%%~f" (echo WinDivert x64 SDK incomplete. Check WDV. 1>&2 & exit /b 2)
cl %FLAGS% "/d1trimfile:%CD%" "/pathmap:%CD%=." /Ibackend\shared /I"%WDV%\include" backend\relay\src\NetPenRelay.cpp bin\relay.res /Fobin\NetPenRelay.obj /Febin\NetPenRelay.exe /link /Brepro "%WDV%\x64\WinDivert.lib" ws2_32.lib iphlpapi.lib advapi32.lib legacy_stdio_definitions.lib || exit /b 1
copy /y "%WDV%\x64\WinDivert.dll" "bin\WinDivert.dll" >nul || exit /b 1
exit /b 0
:test
set "TESTLIB="
if /i "%~nx2"=="relay_tests.cpp" (
    set "INCLUDE=%WDV%\include;%CD%\backend\shared;%INCLUDE%"
    set "LIB=%WDV%\x64;%LIB%"
    set "TESTLIB=WinDivert.lib ws2_32.lib iphlpapi.lib advapi32.lib legacy_stdio_definitions.lib"
    copy /y "%WDV%\x64\WinDivert.dll" "bin\WinDivert.dll" >nul || exit /b 1
)
if not exist "native-tests\%~nx2" goto usage
if not "%~3"=="" set "INCLUDE=%~f3;%INCLUDE%"
if not "%~3"=="" set "FLAGS=%FLAGS% /DNETPEN_OTHER_SOURCE"
cl %FLAGS% "/d1trimfile:%CD%" "/pathmap:%CD%=." "native-tests\%~nx2" "/Fobin\%~n2.obj" "/Febin\%~n2.exe" /link /SUBSYSTEM:CONSOLE /ENTRY:mainCRTStartup /MANIFEST:EMBED %TESTLIB% || exit /b 1
"bin\%~n2.exe"
exit /b %errorlevel%
:usage
echo Usage: build.cmd [app ^| web ^| relay ^| test FILE.cpp]
exit /b 2
