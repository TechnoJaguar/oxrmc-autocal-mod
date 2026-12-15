@echo off
rem OVRMC AutoCal uninstaller - double-click this file. The work is done by scripts\uninstall.ps1;
rem options given here are passed on (see the top of that file), e.g.  uninstall.bat -List
set "OVRMC_HERE=%~dp0"
rem Leave the programs folder so that it can be removed (no setlocal: that would return to it at the end).
cd /d "%TEMP%" 2>nul
if not exist "%OVRMC_HERE%scripts\uninstall.ps1" (
	echo.
	echo   The "scripts" folder is missing next to this file.
	echo   Run uninstall.bat from the OVRMC AutoCal programs folder or from the unpacked zip.
	echo.
	pause
	exit /b 1
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%OVRMC_HERE%scripts\uninstall.ps1" -FromBatch %*
exit /b %ERRORLEVEL%
