@echo off
REM Double-click to build Coal. Output is also saved to build.log.
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Build Coal.ps1"
