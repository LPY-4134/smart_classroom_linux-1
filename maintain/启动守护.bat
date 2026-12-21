@echo off
chcp 65001 >nul
cd /d "%~dp0"
title Smart Classroom Watchdog

where pwsh >nul 2>nul
if %errorlevel%==0 (
    pwsh -NoProfile -ExecutionPolicy Bypass -File "%~dp0board-watchdog.ps1" %*
) else (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0board-watchdog.ps1" %*
)

echo.
echo [watchdog stopped] logs are in .\logs\
pause
