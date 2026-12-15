@echo off
rem OVRMC AutoCal installer - double-click this file. The work is done by scripts\install.ps1;
rem options given here are passed on (see the top of that file), e.g.  install.bat -Shortcuts no
if not exist "%~dp0scripts\install.ps1" (
	echo.
	echo   The "scripts" folder is missing next to this file.
	echo   Unpack the whole zip first ^(right-click it, "Extract All..."^), then run install.bat from the unpacked folder.
	echo.
	pause
	exit /b 1
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\install.ps1" -FromBatch %*
exit /b %ERRORLEVEL%
