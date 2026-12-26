@echo off

rem DOOM II for PlayStation: build the CD images from your own DOOM2.WAD (no PlayStation SDK needed)

rem   make_disc.bat "C:\path\to\DOOM2.WAD"

rem The images go to the out folder. Put LICENSEA.DAT / LICENSEE.DAT into the license folder first

rem (see license\README.txt).

cd /d "%~dp0"

if "%~1"=="" (

    echo usage: make_disc.bat "C:\path\to\DOOM2.WAD"

    pause

    exit /b 1

)

python tools\make_disc.py --wad "%~1"

if errorlevel 1 pause

