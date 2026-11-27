@echo off
REM ============================================================
REM  WL_wt Field Tool - build Windows exe inside conda env
REM  Requires: Anaconda/Miniconda  (setup_env.bat creates the env)
REM  Output  : dist\WLWT_FieldTool.exe
REM ============================================================
setlocal EnableExtensions
chcp 65001 >nul 2>&1
cd /d "%~dp0"

set "ENV_NAME=wlwt_field"
set "APP_NAME=WLWT_FieldTool"
set "CONDA_BAT="

call :find_conda
if not defined CONDA_BAT (
  echo [ERROR] Anaconda / Miniconda not found. Run setup_env.bat first.
  goto :fail
)

echo [1/5] checking environment "%ENV_NAME%" ...
call "%CONDA_BAT%" env list | findstr /r /c:"^%ENV_NAME% " >nul
if errorlevel 1 (
  echo        not found ^-^> creating from environment.yml
  echo y| call "%CONDA_BAT%" env create -f "environment.yml"
  if errorlevel 1 (
    echo        env create failed ^-^> fallback to minimal conda create + pip
    call "%CONDA_BAT%" create -n %ENV_NAME% -c conda-forge python=3.11 pip -y
    if errorlevel 1 goto :fail
  )
)

call "%CONDA_BAT%" activate %ENV_NAME%
if errorlevel 1 goto :fail
python -c "import sys;print('        python',sys.version.split()[0],sys.executable)"
echo.

echo [2/5] checking packages ...
python -c "import tkinter,serial,PyInstaller" >nul 2>&1
if errorlevel 1 (
  echo        missing ^-^> pip install
  python -m pip install -r requirements.txt "pyinstaller>=6.3"
  if errorlevel 1 goto :fail
  python -c "import tkinter,serial,PyInstaller" >nul 2>&1
  if errorlevel 1 goto :fail
)
python -c "import PyInstaller;print('        pyinstaller',PyInstaller.__version__)"
echo.

echo [3/5] cleaning previous output ...
if exist "build" rmdir /s /q "build"
if exist "dist" rmdir /s /q "dist"
if exist "%APP_NAME%.spec" del /q "%APP_NAME%.spec"
echo        done
echo.

echo [4/5] building %APP_NAME%.exe ...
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
echo.

echo [5/5] verifying output ...
if not exist "dist\%APP_NAME%.exe" (
  echo        ERROR: dist\%APP_NAME%.exe not created
  goto :fail
)
for %%F in ("dist\%APP_NAME%.exe") do echo        file : %%~fF  ^(%%~zF bytes^)

echo        smoke test - launching for 4 seconds ...
start "" "dist\%APP_NAME%.exe"
timeout /t 4 /nobreak >nul
tasklist /fi "IMAGENAME eq %APP_NAME%.exe" 2>nul | findstr /i "%APP_NAME%.exe" >nul
if errorlevel 1 (
  echo        WARN: process not detected ^(antivirus delay or startup error^)
  echo              run dist\%APP_NAME%.exe by hand and check.
) else (
  echo        OK  : window process is running
  taskkill /f /im %APP_NAME%.exe >nul 2>&1
)
if exist "README.md" copy /y "README.md" "dist\README.md" >nul

echo.
echo ============================================================
echo   BUILD OK
echo   deliver : %CD%\dist\%APP_NAME%.exe
echo ============================================================
pause
exit /b 0

:fail
echo.
echo *** BUILD FAILED - see the message above.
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
