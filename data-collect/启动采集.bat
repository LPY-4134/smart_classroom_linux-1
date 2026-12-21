@echo off
chcp 65001 >nul
cd /d "%~dp0"
title Smart Classroom Data Collector

rem find the only .ps1 in this folder (keeps this file pure ASCII so cmd never garbles it)
set "PSFILE="
for %%F in ("%~dp0*.ps1") do set "PSFILE=%%~fF"
if "%PSFILE%"=="" (
    echo [error] no .ps1 script found in this folder
    pause
    exit /b 1
)

where pwsh >nul 2>nul
if %errorlevel%==0 (
    pwsh -NoProfile -ExecutionPolicy Bypass -File "%PSFILE%" %*
) else (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%PSFILE%" %*
)

echo.
echo [collector stopped] data is in .\data folder
pause
