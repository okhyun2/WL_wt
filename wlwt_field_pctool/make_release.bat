@echo off
REM ============================================================
REM  WL_wt Field Tool - distribution package builder
REM  Output : release\WLWT_FieldTool_v<ver>_<date>\ + same .zip
REM  Usage  : make_release.bat          build + package
REM           make_release.bat nobuild  package existing dist exe
REM ============================================================
setlocal EnableExtensions
chcp 65001 >nul 2>&1
cd /d "%~dp0"

set "ENV_NAME=wlwt_field"
set "APP_NAME=WLWT_FieldTool"
set "CONDA_BAT="
set "DO_BUILD=1"
if /i "%~1"=="nobuild" set "DO_BUILD=0"

call :find_conda
if not defined CONDA_BAT (
  echo [ERROR] Anaconda / Miniconda not found. Run setup_env.bat first.
  goto :fail
)

echo [1/8] environment "%ENV_NAME%" ...
call "%CONDA_BAT%" env list | findstr /r /c:"^%ENV_NAME% " >nul
if errorlevel 1 (
  echo        not found -^> run setup_env.bat first
  goto :fail
)
call "%CONDA_BAT%" activate %ENV_NAME%
if errorlevel 1 goto :fail
python -c "import tkinter,serial,PyInstaller" >nul 2>&1
if errorlevel 1 (
  echo        packages missing -^> run setup_env.bat first
  goto :fail
)
echo        ok
echo.

echo [2/8] reading version ...
set "VER="
for /f "tokens=3" %%V in ('findstr /b /c:"APP_VERSION = " wlwt_field_tool.py') do set "VER=%%~V"
if not defined VER (
  echo        ERROR: APP_VERSION not found in wlwt_field_tool.py
  goto :fail
)
echo        version : %VER%
for /f "delims=" %%D in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd" 2^>nul') do set "STAMP=%%D"
for /f "delims=" %%D in ('powershell -NoProfile -Command "Get-Date -Format HH:mm" 2^>nul') do set "HMT=%%D"
if not defined STAMP set "STAMP=%DATE:/=%"
if not defined HMT set "HMT=unknown"
set "STAMP=%STAMP: =%"
set "STAMP=%STAMP:.=%"
set "REL_NAME=%APP_NAME%_v%VER%_%STAMP%"
echo        package : %REL_NAME%
echo.

echo [3/8] building executable ...
if "%DO_BUILD%"=="1" (
  if exist "build" rmdir /s /q "build"
  if exist "dist" rmdir /s /q "dist"
  if exist "%APP_NAME%.spec" del /q "%APP_NAME%.spec"
  pyinstaller --noconfirm --clean --onefile --noconsole ^
    --name "%APP_NAME%" ^
  --icon "wlwt.ico" ^
    --exclude-module numpy ^
    --exclude-module pandas ^
    --exclude-module matplotlib ^
    --exclude-module scipy ^
    --exclude-module PIL ^
    --exclude-module PyQt5 ^
    --exclude-module PyQt6 ^
    --exclude-module PySide2 ^
    --exclude-module PySide6 ^
    --exclude-module IPython ^
    --exclude-module pytest ^
    wlwt_field_tool.py
  if errorlevel 1 goto :fail
) else (
  echo        nobuild -^> reusing existing dist\%APP_NAME%.exe
)
if not exist "dist\%APP_NAME%.exe" (
  echo        ERROR: dist\%APP_NAME%.exe not found
  goto :fail
)
for %%F in ("dist\%APP_NAME%.exe") do echo        exe : %%~zF bytes
echo.

echo [4/8] preparing release folder ...
if exist "release\%REL_NAME%" rmdir /s /q "release\%REL_NAME%"
mkdir "release\%REL_NAME%" 2>nul
if not exist "release\%REL_NAME%" (
  echo        ERROR: cannot create release\%REL_NAME%
  goto :fail
)
echo        release\%REL_NAME%
echo.

echo [5/8] copying files ...
copy /y "dist\%APP_NAME%.exe" "release\%REL_NAME%\%APP_NAME%.exe" >nul
if errorlevel 1 (
  echo        ERROR: copy failed
  goto :fail
)
if exist "README.md" copy /y "README.md" "release\%REL_NAME%\README.md" >nul
echo        done
echo.

echo [6/8] writing RELEASE.txt ...
> "release\%REL_NAME%\RELEASE.txt" (
  echo WL_wt Field Tool - Distribution Package
  echo =========================================
  echo Product    : WL_wt meter field maintenance tool
  echo Version    : %VER%
  echo Built at   : %STAMP% %HMT%
  echo Executable : %APP_NAME%.exe
  echo Platform   : Windows 10 / 11 ^(x64^)
  echo.
  echo Package contents
  echo   %APP_NAME%.exe : run this file, no Python install needed
  echo   README.md      : field usage guide
  echo   RELEASE.txt    : this file
  echo   SHA256SUMS.txt : integrity checksum
  echo.
  echo First run
  echo   1. Double-click %APP_NAME%.exe
  echo   2. If Windows SmartScreen appears, click More info then Run anyway
  echo   3. Follow the 6 steps shown in the app
  echo.
  echo Firmware update needs STM32CubeProgrammer ^(free, from ST^).
  echo The app checks for it automatically at step 6.
  echo.
  echo Build environment
  echo   conda env : %ENV_NAME% ^(see environment.yml^)
  echo   python    : 3.11 ^(conda-forge^)
  echo   packages  : pyserial, pyinstaller
)
if errorlevel 1 (
  echo        ERROR: RELEASE.txt failed
  goto :fail
)
echo        done
echo.

echo [7/8] computing SHA256 ...
powershell -NoProfile -ExecutionPolicy Bypass -Command "$p='%CD%\release\%REL_NAME%\%APP_NAME%.exe'; $h=(Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToLower(); Set-Content -LiteralPath '%CD%\release\%REL_NAME%\SHA256SUMS.txt' -Value ($h + '  %APP_NAME%.exe') -Encoding ascii" >nul 2>&1
if not exist "release\%REL_NAME%\SHA256SUMS.txt" (
  echo        WARN: PowerShell failed, using certutil
  certutil -hashfile "release\%REL_NAME%\%APP_NAME%.exe" SHA256 > "release\%REL_NAME%\SHA256SUMS.txt" 2>nul
)
if exist "release\%REL_NAME%\SHA256SUMS.txt" (
  echo        hash : 
  type "release\%REL_NAME%\SHA256SUMS.txt"
) else (
  echo        WARN: checksum not created ^(package still usable^)
)
echo.

echo [8/8] creating zip archive ...
set "ZIP_PATH=%CD%\release\%REL_NAME%.zip"
if exist "%ZIP_PATH%" del /q "%ZIP_PATH%"
powershell -NoProfile -ExecutionPolicy Bypass -Command "Compress-Archive -Path '%CD%\release\%REL_NAME%\*' -DestinationPath '%ZIP_PATH%' -Force" >nul 2>&1
if not exist "%ZIP_PATH%" (
  echo        ERROR: zip creation failed
  echo        the folder release\%REL_NAME% is still ready to copy by hand
  goto :fail
)
for %%F in ("%ZIP_PATH%") do echo        zip  : %%~zF bytes
echo.

echo ============================================================
echo   RELEASE OK
echo.
echo   folder : %CD%\release\%REL_NAME%
echo   zip    : %ZIP_PATH%
echo.
echo   distribute the .zip to field engineers.
echo ============================================================
pause
exit /b 0

:fail
echo.
echo *** RELEASE FAILED - see the message above.
pause
exit /b 1

REM ------------------------------------------------------------
:find_conda
for %%D in (
  "%USERPROFILE%\anaconda3"
  "%USERPROFILE%\Anaconda3"
  "%USERPROFILE%\miniconda3"
  "%USERPROFILE%\Miniconda3"
  "%LOCALAPPDATA%\anaconda3"
  "%LOCALAPPDATA%\miniconda3"
  "%ProgramData%\Anaconda3"
  "%ProgramData%\Miniconda3"
  "C:\Anaconda3"
  "C:\Miniconda3"
  "C:\ProgramData\Anaconda3"
  "C:\ProgramData\Miniconda3"
) do (
  if not defined CONDA_BAT if exist "%%~D\condabin\conda.bat" set "CONDA_BAT=%%~D\condabin\conda.bat"
)
if defined CONDA_BAT goto :eof
for /f "delims=" %%W in ('where conda 2^>nul') do (
  if not defined CONDA_BAT (
    for %%X in ("%%~dpW..") do (
      if exist "%%~fX\condabin\conda.bat" set "CONDA_BAT=%%~fX\condabin\conda.bat"
    )
  )
)
if defined CONDA_BAT goto :eof
if defined CONDA_PREFIX if exist "%CONDA_PREFIX%\condabin\conda.bat" set "CONDA_BAT=%CONDA_PREFIX%\condabin\conda.bat"
goto :eof
