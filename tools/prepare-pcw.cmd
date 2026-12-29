@echo off
rem SPDX-License-Identifier: MIT
setlocal
if "%~1"=="" (
  echo Usage: %~nx0 output-directory 1>&2
  exit /b 2
)
set "source=%~dp0..\drivers\video\op8venus\op8venus.man"
if not exist "%source%" exit /b 1
if not exist "%~f1" mkdir "%~f1"
pushd "%~f1" || exit /b 1
ctrpp.exe -o op8pcw.h -rc op8pcw.rc "%source%" || goto error
rc.exe /nologo /fo op8pcw.res op8pcw.rc || goto error
if not exist op8pcw.h goto error
if not exist op8pcw.res goto error
popd
exit /b 0
:error
popd
exit /b 1
