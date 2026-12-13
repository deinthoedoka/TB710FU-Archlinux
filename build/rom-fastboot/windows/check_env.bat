@echo off
chcp 65001 >nul
title TB710FU Fastboot Environment Check
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\check_env.ps1" %*
set "RC=%ERRORLEVEL%"
echo.
pause
exit /b %RC%
