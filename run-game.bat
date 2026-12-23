@echo off
setlocal
rem Runs a PS2 .iso (or .bin / .elf) in the PS2 Mobile core and saves the output to log.txt.
rem Either drag the game file onto this .bat, or double-click it and paste the file's path.
set "GAME=%~1"
if "%GAME%"=="" (
  echo Paste the full path of your game .iso below, or drag the file into this window,
  echo then press Enter.
  echo.
  set /p "GAME=Game file: "
)
if not defined GAME (
  echo No file given.
  pause
  exit /b
)
rem Remove any quotes Windows added around the path.
set "GAME=%GAME:"=%"
if not exist "%GAME%" (
  echo Can't find "%GAME%"
  echo Tip: in File Explorer, right-click the .iso and choose "Copy as path", then paste it here.
  pause
  exit /b
)
echo.
echo Running "%GAME%" ... this can take up to a minute.
"%~dp0ps2run.exe" "%GAME%" --frames 600 > "%~dp0log.txt" 2>&1
type "%~dp0log.txt"
echo.
echo The log was saved to "%~dp0log.txt"
pause
