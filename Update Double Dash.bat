@echo off
rem Update Double Dash!!: double-click. Gets the latest code from GitHub,
rem rebuilds what changed, and starts the game.
setlocal DisableDelayedExpansion
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\build-mkdd.ps1" -Pull -Run
set "launch_status=%errorlevel%"
if not "%launch_status%"=="0" (
    echo.
    echo The update stopped. The message above says where; copy it.
    pause
)
exit /b %launch_status%
