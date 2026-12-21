@echo off
rem Play Double Dash!!: double-click. Starts the game; the first time (or if it
rem isn't built yet) it builds it first, which takes a while.
setlocal DisableDelayedExpansion
if /i "%~1"=="-Arcade" goto :arcade
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\build-mkdd.ps1" -Play %*
set "launch_status=%errorlevel%"
if not "%launch_status%"=="0" (
    echo.
    echo The build stopped. The message above says where; copy it.
    pause
)
exit /b %launch_status%

:arcade
if not "%~3"=="" (
    echo Usage: "%~nx0" -Arcade [gp^|gp2-us^|gp2-jp^|ISO^|GCM]
    echo For other arcade options, use Play Mario Kart Arcade GP.bat.
    exit /b 1
)
if "%~2"=="" (
    "%~dp0Play Mario Kart Arcade GP.bat"
) else if /i "%~x2"==".iso" (
    "%~dp0Play Mario Kart Arcade GP.bat" -Image "%~2"
) else if /i "%~x2"==".gcm" (
    "%~dp0Play Mario Kart Arcade GP.bat" -Image "%~2"
) else (
    "%~dp0Play Mario Kart Arcade GP.bat" -Game "%~2"
)
