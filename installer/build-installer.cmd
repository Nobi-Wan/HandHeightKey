@echo off
rem Builds the HandHeightKey setup with Inno Setup 6 (called by vs\Installer.vcxproj, Release only).
rem   build-installer.cmd [folder with the built DLL, JSON and EXE]
rem The version comes from src\common\hhk_version.h. If Inno Setup is not installed, this only warns.
setlocal EnableExtensions EnableDelayedExpansion
for %%R in ("%~dp0..") do set "ROOT=%%~fR"
set "BIN=%~1"
if "%BIN%"=="" set "BIN=%ROOT%\build\vs\bin\Release\"
if "%BIN:~-1%"=="\" set "BIN=%BIN:~0,-1%"
set "OUT=%ROOT%\build\vs\installer"

set "ISCC="
for %%D in ("%ProgramFiles(x86)%\Inno Setup 6" "%ProgramFiles%\Inno Setup 6" "%LOCALAPPDATA%\Programs\Inno Setup 6" "%ProgramFiles(x86)%\Inno Setup 7" "%ProgramFiles%\Inno Setup 7") do (
  if not defined ISCC if exist "%%~D\ISCC.exe" set "ISCC=%%~D\ISCC.exe"
)
if not defined ISCC (
  for /f "delims=" %%I in ('where ISCC.exe 2^>nul') do if not defined ISCC set "ISCC=%%I"
)
if not defined ISCC (
  echo %~nx0 : warning HHK001: Inno Setup 6 not found - setup not built. Get it from https://jrsoftware.org/isdl.php
  exit /b 0
)

set "VER="
for /f "tokens=3" %%V in ('findstr /b /c:"#define HHK_VERSION " "%ROOT%\src\common\hhk_version.h"') do set "VER=%%~V"
if not defined VER (
  echo %~nx0 : error HHK002: version not found in src\common\hhk_version.h
  exit /b 1
)
for %%F in (XR_APILAYER_NOVENDOR_handheightkey.dll XR_APILAYER_NOVENDOR_handheightkey.json HandHeightKeyCompanion.exe) do (
  if not exist "%BIN%\%%F" (
    echo %~nx0 : error HHK003: "%BIN%\%%F" missing - build Layer and Companion first
    exit /b 1
  )
)

echo Building setup %VER% with "%ISCC%"
"%ISCC%" /Q "/DBuildDir=%BIN%" "/DOutputDir=%OUT%" "/DAppVersion=%VER%" "%ROOT%\installer\HandHeightKey.iss"
if errorlevel 1 exit /b 1
echo Setup written to %OUT%
exit /b 0
