@echo off
rem doom2psx: builds build\doom2psx.exe, build\DOOM2.DAT and the CD images cd\doom2psx(_eu).cue
rem   build.bat --wad "D:\path\DOOM2.WAD"   - convert the WAD and build everything
rem   build.bat                              - rebuild the code, keep build\DOOM2.DAT
rem   build.bat --sdk "D:\path\psyq"         - use a PsyQ folder other than .\sdk
rem   build.bat --test 2                     - automated test build (build\doomtest2.cue)
cd /d "%~dp0"
python tools\build.py %*
if errorlevel 1 pause
