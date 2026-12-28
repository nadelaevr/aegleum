@echo off
setlocal
cd /d "%~dp0"
if "%~1"=="" (
  echo Drag a DICOM folder onto this file.
  echo.
  pause
  exit /b 1
)
echo Scanning "%~1" ...
"%~dp0pet-viewer-native.exe" --selftest "%~1"
echo.
echo Report: %~dp0selftest.txt
echo Image:  %~dp0selftest.bmp
echo.
pause
