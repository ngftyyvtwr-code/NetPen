@echo off
setlocal DisableDelayedExpansion
rem Read the directory as data so that spaces, quotes and metacharacters survive.
set "NETPEN_HOME=%~dp0"
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -Command ^
  "$ErrorActionPreference='Stop'; $dir=[IO.DirectoryInfo]$env:NETPEN_HOME; $name='NetPenApp.exe';" ^
  "$roots=@($dir); if ($dir.Name -eq 'scripts') { $roots+=$dir.Parent };" ^
  "foreach ($root in $roots) { foreach ($relative in @($name, ('build\Release\' + $name))) {" ^
  "  $target=Join-Path $root.FullName $relative; if ([IO.File]::Exists($target)) {" ^
  "    Start-Process -FilePath $target -WorkingDirectory ([IO.Path]::GetDirectoryName($target)) -Verb RunAs; exit 0" ^
  "  } } }; throw ('File not found: ' + $name)"
if errorlevel 1 (pause & exit /b 1)
exit /b 0
