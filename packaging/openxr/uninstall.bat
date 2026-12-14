@echo off
rem OXRMC AutoCal uninstaller - double-click this file. The work is done by scripts\uninstall-openxr.ps1.
rem The scripts are run from a copy, so that the installation folder (this file included) can be removed.
set "OXRMC_HERE=%~dp0"
set "OXRMC_TMP=%TEMP%\oxrmc-autocal-uninstall"
cd /d "%TEMP%" 2>nul
if not exist "%OXRMC_TMP%" mkdir "%OXRMC_TMP%"
copy /y "%OXRMC_HERE%scripts\*.ps1" "%OXRMC_TMP%\" >nul
powershell -NoProfile -ExecutionPolicy Bypass -File "%OXRMC_TMP%\uninstall-openxr.ps1" -InstallDir "%OXRMC_HERE%." -FromBatch %* & exit /b
