@echo off
rem OXRMC AutoCal installer - double-click this file. The work is done by scripts\install-openxr.ps1;
rem options given here are passed on (see the top of that file), e.g.  install.bat -Shortcuts no
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\install-openxr.ps1" -FromBatch %*
exit /b %ERRORLEVEL%
