@echo off
REM Double-click launcher: runs serve-apk.ps1, which asks for admin once to open
REM the firewall port, then serves the APK to the phone.
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0serve-apk.ps1" %*
echo.
echo server stopped.
pause
