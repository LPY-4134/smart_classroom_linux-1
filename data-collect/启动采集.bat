@echo off
chcp 65001 >nul
cd /d "%~dp0"
title Smart Classroom Data Collector

rem find the collector: take the only .ps1 in this folder, skipping backups
rem (old version lives in .\old\, so the wildcard never reaches it)
set "PSFILE="
for %%F in ("%~dp0*.ps1") do (
    echo %%~nxF | findstr /i /c:"v1-" /c:"bak" >nul || set "PSFILE=%%~fF"
)
if "%PSFILE%"=="" (
    echo [error] no .ps1 script found in this folder
    pause
    exit /b 1
)

echo [run] %PSFILE%
where pwsh >nul 2>nul
if %errorlevel%==0 (
    pwsh -NoProfile -ExecutionPolicy Bypass -File "%PSFILE%" %*
) else (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%PSFILE%" %*
)

echo.
echo [collector stopped] data is in .\data folder
pause
