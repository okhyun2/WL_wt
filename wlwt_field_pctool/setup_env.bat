@echo off
REM ============================================================
REM  WL_wt Field Tool - Anaconda environment setup
REM  Creates (or updates) conda env "wlwt_field" from environment.yml
REM  Works with conda 4.6 and newer (no -y on "conda env create")
REM ============================================================
setlocal EnableExtensions
chcp 65001 >nul 2>&1
cd /d "%~dp0"

set "ENV_NAME=wlwt_field"
set "CONDA_BAT="

call :find_conda
if not defined CONDA_BAT (
  echo.
  echo [ERROR] Anaconda / Miniconda was not found on this PC.
  echo         Install it first:  https://www.anaconda.com/download
  echo         Then run this script again.
  goto :fail
)

echo [1/4] conda found : %CONDA_BAT%
call "%CONDA_BAT%" --version
echo.

echo [2/4] checking environment "%ENV_NAME%" ...
call "%CONDA_BAT%" env list | findstr /r /c:"^%ENV_NAME% " >nul
if errorlevel 1 (
  echo        not found  -^> creating from environment.yml
  echo y| call "%CONDA_BAT%" env create -f "environment.yml"
  if errorlevel 1 (
    echo.
    echo        env create failed ^-^> fallback to minimal conda create + pip
    call :fallback_create
    if errorlevel 1 goto :fail
  )
) else (
  echo        exists     -^> updating from environment.yml
  echo y| call "%CONDA_BAT%" env update -f "environment.yml" --prune
  if errorlevel 1 (
    echo        env update failed ^-^> fallback refresh
    call :fallback_create
    if errorlevel 1 goto :fail
  )
)
echo.

echo [3/4] activating "%ENV_NAME%" ...
call "%CONDA_BAT%" activate %ENV_NAME%
if errorlevel 1 goto :fail
where python
echo.

echo [4/4] verifying packages ...
python -c "import sys,tkinter,serial,PyInstaller;print('  python   :',sys.version.split()[0]);print('  tkinter  :',tkinter.TkVersion);print('  pyserial :',serial.__version__);print('  pyinst   :',PyInstaller.__version__)"
if errorlevel 1 (
  echo        package check failed -^> pip fallback
  python -m pip install -r requirements.txt "pyinstaller>=6.3"
  if errorlevel 1 goto :fail
  python -c "import sys,tkinter,serial,PyInstaller;print('  recheck OK :',sys.version.split()[0])"
  if errorlevel 1 goto :fail
)

echo.
echo ============================================================
echo   DONE. Environment "%ENV_NAME%" is ready.
echo.
echo   Build exe      : build_exe.bat
echo   Run from source: run_app.bat
echo   Manual shell   : conda activate %ENV_NAME%
echo ============================================================
pause
exit /b 0

:fail
echo.
echo *** SETUP FAILED - see the message above.
echo     Manual route:
echo       conda create -n %ENV_NAME% -c conda-forge python=3.11 pip -y
echo       conda activate %ENV_NAME%
echo       pip install pyserial "pyinstaller^>=6.3"
pause
exit /b 1

REM ------------------------------------------------------------
REM  Minimal fallback: python only from conda, rest via pip.
REM  Useful when an older conda solver cannot resolve environment.yml.
:fallback_create
call "%CONDA_BAT%" env list | findstr /r /c:"^%ENV_NAME% " >nul
if errorlevel 1 (
  call "%CONDA_BAT%" create -n %ENV_NAME% -c conda-forge python=3.11 pip -y
  if errorlevel 1 exit /b 1
)
call "%CONDA_BAT%" activate %ENV_NAME%
if errorlevel 1 exit /b 1
python -m pip install --upgrade pip
python -m pip install pyserial "pyinstaller>=6.3"
if errorlevel 1 exit /b 1
exit /b 0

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
