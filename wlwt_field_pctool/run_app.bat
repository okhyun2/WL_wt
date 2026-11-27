@echo off
REM ============================================================
REM  Run WL_wt Field Tool from source inside conda env (dev mode)
REM ============================================================
setlocal EnableExtensions
chcp 65001 >nul 2>&1
cd /d "%~dp0"

set "ENV_NAME=wlwt_field"
set "CONDA_BAT="

call :find_conda
if not defined CONDA_BAT (
  echo [ERROR] Anaconda / Miniconda not found. Run setup_env.bat first.
  pause
  exit /b 1
)

call "%CONDA_BAT%" activate %ENV_NAME% 2>nul
if errorlevel 1 (
  echo [ERROR] environment "%ENV_NAME%" missing. Run setup_env.bat first.
  pause
  exit /b 1
)

echo launching from : %CD%
python wlwt_field_tool.py
if errorlevel 1 pause
exit /b 0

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
