@echo off
setlocal
title PS2 game test
cd /d "%~dp0"
rem Drag a game (.iso, .bin, .chd, .cso) onto this file. It plays the first two and a half
rem minutes without a window, then puts what happened into a zip file next to it.
set "GAME=%~1"
if "%GAME%"=="" set /p "GAME=Drag the game file into this window, then press Enter: "
if not defined GAME exit /b
set "GAME=%GAME:"=%"
if not exist "%GAME%" (
  echo Can't find "%GAME%"
  pause
  exit /b
)
set "OUT=results-%RANDOM%"
mkdir "%OUT%"
cd "%OUT%"
set PS2_EE_CPI=2
set PS2_STUCK=1
set PS2_DISC_RECORD=disc
echo.
echo Testing "%GAME%"
echo There is no picture and no text while it works. It takes about 2 to 5 minutes.
"%~dp0ps2run.exe" "%GAME%" --frames 9000 --card test --ppm end.ppm --shots 150 --press 2700:4000 --press 2880:4000 --press 3060:4000 --press 3240:4000 --press 3420:4000 --press 3600:4000 --press 3780:4000 --press 3960:4000 --press 4140:4000 --press 4320:4000 --press 4500:4000 --press 4680:4000 --press 4860:4000 --press 5040:4000 --press 5220:4000 --press 5400:4000 --press 5580:4000 --press 5760:4000 --press 5940:4000 --press 6120:4000 --press 6300:4000 --press 6480:4000 --press 6660:4000 --press 6840:4000 --press 7020:4000 --press 7200:4000 --press 7380:4000 --press 7560:4000 --press 7740:4000 --press 7920:4000 --press 8100:4000 --press 8280:4000 --press 8460:4000 --press 8640:4000 --press 8820:4000 --press 2610:0008 --press 3150:0008 --press 3690:0008 --press 4230:0008 --press 4770:0008 --press 5310:0008 --press 5850:0008 --press 6390:0008 --press 6930:0008 --press 7470:0008 --press 8010:0008 --press 8550:0008 > log.txt 2>&1
cd ..
powershell -NoProfile -Command "Compress-Archive -Path '%OUT%\*.txt','%OUT%\*.ppm' -DestinationPath '%OUT%.zip'"
echo.
if exist "%OUT%.zip" (echo Finished. Send Claude the file %OUT%.zip from this folder.) else (echo Finished. Send Claude log.txt from the folder %OUT%.)
pause
