@echo off
rem Double-click to install / update Agy Island. Pass -Uninstall to remove.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" %*
echo.
pause
