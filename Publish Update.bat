@echo off
title Publish a Coal update
REM Builds Coal, makes the installer, signs it with your release key and uploads it to CoalStudio.gg.
REM Everyone gets "Update now / Later" the next time they open Coal.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0installer\Release-Coal.ps1" %*
