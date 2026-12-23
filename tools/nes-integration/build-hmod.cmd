@echo off
setlocal
if "%~1"=="" (
    echo Usage: %~nx0 ^<firmware.hsqs^> [output.hmod]
    exit /b 2
)
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0build-hmod.ps1" %*
exit /b %errorlevel%
