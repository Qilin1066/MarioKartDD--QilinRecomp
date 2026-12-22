@echo off
setlocal DisableDelayedExpansion
if /i "%~x1"==".iso" goto :image
if /i "%~x1"==".gcm" goto :image
rem Any other file dropped on it: the script says what it is, rather than "not one of gp, gp2-us, gp2-jp".
if not "%~1"=="" if exist "%~1" goto :image
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\play-arcade.ps1" %*
goto :result

:image
if not "%~2"=="" (
    echo Drop one arcade image at a time, or use -Image to pass a path with other options.
    pause
    exit /b 1
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\play-arcade.ps1" -Image "%~1"

:result
set "launch_status=%errorlevel%"
if not "%launch_status%"=="0" pause
exit /b %launch_status%
