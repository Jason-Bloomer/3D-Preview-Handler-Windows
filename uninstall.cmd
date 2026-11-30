@echo off
setlocal EnableExtensions
title 3D Model Preview - Uninstall
set "REGSVR=%SystemRoot%\System32\regsvr32.exe"
if exist "%SystemRoot%\Sysnative\regsvr32.exe" set "REGSVR=%SystemRoot%\Sysnative\regsvr32.exe"
set "MACHINE=%ProgramFiles%\ModelPreview"
set "USERDIR=%LOCALAPPDATA%\Programs\ModelPreview"

if /i "%~1"=="/machine" goto :machine

if exist "%MACHINE%\ModelPreview.dll" (
    net session >nul 2>&1
    if errorlevel 1 (
        echo Removing the machine-wide install needs admin rights; Windows will ask.
        set "MP_SELF=%~f0"
        powershell -NoProfile -ExecutionPolicy Bypass -Command "$q=[char]34; try { $p = Start-Process -FilePath $env:ComSpec -ArgumentList ('/c ' + $q + $q + $env:MP_SELF + $q + ' /machine' + $q) -Verb RunAs -Wait -PassThru; exit $p.ExitCode } catch { exit 1223 }" <nul
    ) else (
        call :removemachine
    )
)

if exist "%USERDIR%\ModelPreview.dll" (
    "%REGSVR%" /s /u "%USERDIR%\ModelPreview.dll"
    taskkill /f /im prevhost.exe >nul 2>&1
    ping -n 2 127.0.0.1 >nul
    del /f /q "%USERDIR%\ModelPreview*.dll" >nul 2>&1
)
rmdir /s /q "%LOCALAPPDATA%\ModelPreview" >nul 2>&1

echo.
echo Uninstalled. Any handler another program had registered for these file types was restored.
choice /c YN /m "Restart Explorer now so the change takes effect"
if errorlevel 2 goto :done
taskkill /f /im explorer.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul
del /f /q /a "%LOCALAPPDATA%\Microsoft\Windows\Explorer\thumbcache_*.db" >nul 2>&1
start "" explorer.exe
:done
pause
exit /b 0

:machine
call :removemachine
ping -n 3 127.0.0.1 >nul
exit /b 0

:removemachine
"%REGSVR%" /s /u "%MACHINE%\ModelPreview.dll"
taskkill /f /im prevhost.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul
del /f /q "%MACHINE%\ModelPreview*.dll" "%MACHINE%\ModelPreviewDiag.exe" >nul 2>&1
if exist "%MACHINE%\ModelPreview.dll" (
    echo The DLL is still in use; it will be removable after Explorer restarts:
    echo     "%MACHINE%"
)
exit /b 0
