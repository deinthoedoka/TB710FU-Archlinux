@echo off
chcp 65001 >nul
title TB710FU Package SHA256 Verification
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\verify_files.ps1" %*
set "RC=%ERRORLEVEL%"
echo.
pause
exit /b %RC%
