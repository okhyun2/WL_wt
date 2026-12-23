@echo off
rem ---------------------------------------------------------------
rem  build_all.bat  -  build every IDE configuration in one run
rem
rem    build_all.bat              all 5 configurations
rem    build_all.bat prod         Bootloader + App128 + Boot+App128
rem    build_all.bat verify       App192 + Boot+App192
rem    build_all.bat --no-clean   incremental build
rem    build_all.bat --dry-run    print the commands only
rem
rem  Backend defaults to make (no JVM). Add --ide to use the
rem  stm32cubeidec.exe headless build instead.
rem
rem  No pause at the end on purpose: the Eclipse External Tools
rem  console stays open by itself, and a cmd pause message would be
rem  printed in the console code page (mojibake under UTF-8).
rem  To keep a double-click window open use:  cmd /k build_all.bat
rem ---------------------------------------------------------------
setlocal

set "PY="
where py >nul 2>nul && set "PY=py -3"
if defined PY goto :havepy
where python >nul 2>nul && set "PY=python"
if defined PY goto :havepy
echo [ERR ] Python 3 not found in PATH.
echo        Install Python 3 or add it to PATH, then run again.
goto :fail

:havepy
rem echo the arguments so a mangled call is visible in the header
echo [CALL] %0 %*
%PY% "%~dp0build_all.py" %*
set "RC=%ERRORLEVEL%"
goto :done

:fail
set "RC=9"

:done
exit /b %RC%
