@echo off
setlocal EnableExtensions
title 3D Model Preview - Install
set "HERE=%~dp0"
set "REGSVR=%SystemRoot%\System32\regsvr32.exe"
if exist "%SystemRoot%\Sysnative\regsvr32.exe" set "REGSVR=%SystemRoot%\Sysnative\regsvr32.exe"
set "REGEXE=%SystemRoot%\System32\reg.exe"
if exist "%SystemRoot%\Sysnative\reg.exe" set "REGEXE=%SystemRoot%\Sysnative\reg.exe"

rem Elevated re-entry: do the machine-wide part only, then return to the original window.
if /i "%~1"=="/machine" goto :machine

if not exist "%HERE%ModelPreview.dll" (
    echo ERROR: ModelPreview.dll was not found next to this script.
    echo        Extract the whole zip first, then run install.cmd from the extracted folder.
    pause
    exit /b 1
)
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" (
    echo ERROR: This build is for x64 Windows. ARM64 Windows is not supported.
    pause
    exit /b 1
)

echo 3D Model Preview v1.3 - installing machine-wide (Windows will ask for admin rights).
echo.
net session >nul 2>&1
if not errorlevel 1 (
    rem Already running as administrator.
    call :install "%ProgramFiles%\ModelPreview"
    if errorlevel 1 goto :failed
    set "ELEVATED_SELF=1"
    goto :restart
)

set "MP_SELF=%~f0"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$q=[char]34; try { $p = Start-Process -FilePath $env:ComSpec -ArgumentList ('/c ' + $q + $q + $env:MP_SELF + $q + ' /machine' + $q) -Verb RunAs -Wait -PassThru; exit $p.ExitCode } catch { exit 1223 }" <nul
set "RC=%errorlevel%"
if "%RC%"=="0" goto :restart
if "%RC%"=="1223" (
    echo Admin rights were declined. Installing for your user account only instead.
) else (
    echo The machine-wide install failed ^(code %RC%^). Installing for your user account only instead.
)
call :install "%LOCALAPPDATA%\Programs\ModelPreview"
if errorlevel 1 goto :failed
goto :restart

rem ---------------------------------------------------------------------------
:machine
call :install "%ProgramFiles%\ModelPreview"
set "RC=%errorlevel%"
if "%RC%"=="0" (echo Machine-wide install complete. This window will close.) else (echo Machine-wide install FAILED. & pause)
ping -n 3 127.0.0.1 >nul
exit /b %RC%

rem ---------------------------------------------------------------------------
:install
set "DEST=%~1"
echo Installing to "%DEST%" ...
powershell -NoProfile -ExecutionPolicy Bypass -Command "Get-ChildItem -LiteralPath $env:HERE -File | Unblock-File" <nul >nul 2>&1

rem Remove an older per-user (v1.0) install first, so it can't override this one.
set "OLDDIR=%LOCALAPPDATA%\Programs\ModelPreview"
if /i not "%DEST%"=="%OLDDIR%" if exist "%OLDDIR%\ModelPreview.dll" (
    echo Removing the previous per-user install...
    "%REGSVR%" /s /u "%OLDDIR%\ModelPreview.dll"
    taskkill /f /im prevhost.exe >nul 2>&1
    del /f /q "%OLDDIR%\ModelPreview*.dll" >nul 2>&1
    if exist "%OLDDIR%\ModelPreview.dll" move /y "%OLDDIR%\ModelPreview.dll" "%OLDDIR%\ModelPreview.old%RANDOM%.dll" >nul 2>&1
)

taskkill /f /im prevhost.exe >nul 2>&1
if not exist "%DEST%" mkdir "%DEST%"
if not exist "%DEST%" (echo ERROR: cannot create "%DEST%". & exit /b 2)
del /f /q "%DEST%\ModelPreview.old*.dll" >nul 2>&1
if exist "%DEST%\ModelPreview.dll" move /y "%DEST%\ModelPreview.dll" "%DEST%\ModelPreview.old%RANDOM%.dll" >nul 2>&1
copy /y "%HERE%ModelPreview.dll" "%DEST%\ModelPreview.dll" >nul
if errorlevel 1 (echo ERROR: could not copy the DLL to "%DEST%". & exit /b 3)
for %%F in (ModelPreviewDiag.exe diagnose.cmd uninstall.cmd unblock-models.cmd capture-trace.cmd capture-trace.ps1 check-defaults.ps1) do (
    if exist "%HERE%%%F" copy /y "%HERE%%%F" "%DEST%\%%F" >nul 2>&1
)
call :remove_old_handler
"%REGSVR%" /s "%DEST%\ModelPreview.dll"
if errorlevel 1 (
    echo ERROR: registration failed. Run diagnose.cmd for details.
    exit /b 4
)
echo Registered "%DEST%\ModelPreview.dll"
exit /b 0

rem ---------------------------------------------------------------------------
rem The broken 32-bit .NET "FbxPreviewHandler" from an earlier attempt: back it up, then remove it.
:remove_old_handler
set "OLD={E70E8B17-3B5C-4B58-A9C0-67B51F6D3E8B}"
set "BACKUPDIR=%DEST%\backup"
call :zap "HKLM\Software\Classes\CLSID\%OLD%" hklm64
call :zap "HKLM\Software\Classes\WOW6432Node\CLSID\%OLD%" hklm32
call :zap "HKCU\Software\Classes\CLSID\%OLD%" hkcu64
call :zap "HKCU\Software\Classes\WOW6432Node\CLSID\%OLD%" hkcu32
for %%K in (HKLM\Software\Microsoft\Windows\CurrentVersion\PreviewHandlers HKLM\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\PreviewHandlers HKCU\Software\Microsoft\Windows\CurrentVersion\PreviewHandlers) do (
    %REGEXE% delete %%K /v %OLD% /f >nul 2>&1
)
exit /b 0

:zap
rem (key paths here contain no spaces, so they are passed unquoted)
%REGEXE% query %~1 >nul 2>&1
if errorlevel 1 exit /b 0
if not exist "%BACKUPDIR%" mkdir "%BACKUPDIR%"
%REGEXE% export %~1 "%BACKUPDIR%\old-FbxPreviewHandler-%~2.reg" /y >nul 2>&1
%REGEXE% delete %~1 /f >nul 2>&1
if errorlevel 1 (echo Could not remove %~1) else (echo Removed the old FbxPreviewHandler registration: %~1)
exit /b 0

rem ---------------------------------------------------------------------------
:restart
if exist "%HERE%check-defaults.ps1" powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%check-defaults.ps1" <nul
echo.
echo Installed. Explorer must be restarted to pick up the new handlers ^(your Explorer
echo windows close and reopen; other programs are not affected^). The thumbnail cache
echo is cleared at the same time so model files get fresh thumbnails.
echo.
choice /c YN /m "Restart Explorer now"
if errorlevel 2 goto :later
taskkill /f /im explorer.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul
del /f /q /a "%LOCALAPPDATA%\Microsoft\Windows\Explorer\thumbcache_*.db" >nul 2>&1
if defined ELEVATED_SELF (
    rem Running as admin: let Windows restart the shell itself so Explorer doesn't run elevated.
    ping -n 4 127.0.0.1 >nul
    tasklist /fi "imagename eq explorer.exe" | find /i "explorer.exe" >nul
    if errorlevel 1 start "" explorer.exe
) else (
    start "" explorer.exe
)
echo.
echo Done. Open a folder with models, press Alt+P for the preview pane and click a model.
echo If it still shows "This file can't be previewed", run capture-trace.cmd ^(see README^).
pause
exit /b 0

:later
echo Restart Explorer ^(or sign out and back in^) when convenient.
pause
exit /b 0

:failed
echo.
echo Installation failed. Run diagnose.cmd and send the report it saves on your Desktop.
pause
exit /b 1
