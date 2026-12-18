@echo off
rem Build NetPen.sys + NetPenCtl.exe only (driver development loop).
setlocal
set EWDK=%~1
if "%EWDK%"=="" set EWDK=G:\
set SRC=%~dp0..
set OUT=%SRC%\build\Release
set KITS=%EWDK%Program Files\Windows Kits\10
set INC=%KITS%\Include\10.0.26100.0
set LIBP=%KITS%\Lib\10.0.26100.0
set MSVC=%EWDK%Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207

call "%EWDK%BuildEnv\SetupBuildEnv.cmd" amd64 >nul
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
link /nologo /DRIVER /SUBSYSTEM:NATIVE /ENTRY:FxDriverEntry /INTEGRITYCHECK /MACHINE:X64 /OUT:"%OUT%\driver\NetPen.sys" "%OUT%\obj\DriverEntry.obj" "%OUT%\obj\Callout.obj" "%OUT%\obj\State.obj" fwpkclnt.lib wdmsec.lib ntoskrnl.lib hal.lib wmilib.lib wdfdriverentry.lib wdfldr.lib bufferoverflowfastfailk.lib || exit /b 1

echo === Build NetPenCtl ===
setlocal
set INCLUDE=%INC%\um;%INC%\ucrt;%INC%\shared;%MSVC%\include
set LIB=%LIBP%\um\x64;%LIBP%\ucrt\x64;%MSVC%\lib\x64
cl /nologo /W3 /MT /utf-8 /EHsc /DUNICODE /D_UNICODE /I"%SRC%\shared" "%SRC%\service\src\NetPenCtl.cpp" /Fo"%OUT%\obj\NetPenCtl.obj" /Fe"%OUT%\NetPenCtl.exe" /link fwpuclnt.lib ws2_32.lib legacy_stdio_definitions.lib kernel32.lib || exit /b 1
endlocal

echo === Inf2Cat ===
if exist "%SRC%\driver\NetPen.inf" "%KITS%\bin\10.0.26100.0\x86\Inf2Cat.exe" /driver:"%SRC%\driver" /os:10_X64 /uselocaltime
exit /b 0