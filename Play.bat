@echo off
rem BO1 Zombies portable.
rem   Play.bat                 -> starts the game: the Black Ops front end opens on the Zombies menu
rem                               (Solo, Online lobby, settings with Y). First run imports your game files.
rem   Play.bat zombie_theater  -> straight into Kino der Toten (any zombie_* map or zombietron)
set "GAME=%~dp0build\win-x64"
if not exist "%GAME%\BO1Zombies.exe" set "GAME=%~dp0build\Release"
if not exist "%GAME%\BO1Zombies.exe" set "GAME=%~dp0"
if not exist "%GAME%\BO1Zombies.exe" (echo BO1Zombies.exe not found & pause & exit /b 1)
cd /d "%GAME%"
set "ARGS=+set bo1_zombies 1 +set fs_b "%GAME%" +set fs_h "%GAME%" +set logfile 2"
if "%~1"=="" (
    start "" "%GAME%\BO1Zombies.exe" %ARGS%
) else (
    start "" "%GAME%\BO1Zombies.exe" %ARGS% +set sv_maxclients 1 +map %1
)
