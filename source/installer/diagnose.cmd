@echo off
setlocal
title 3D Model Preview - Diagnostics
rem Drag an FBX that won't preview onto this file (or run it and pick one).
rem It checks every step Explorer goes through, opens a test preview window,
rem and saves ModelPreview-diagnostics.txt on your Desktop.
if exist "%~dp0ModelPreviewDiag.exe" (
    "%~dp0ModelPreviewDiag.exe" %*
) else if exist "%ProgramFiles%\ModelPreview\ModelPreviewDiag.exe" (
    "%ProgramFiles%\ModelPreview\ModelPreviewDiag.exe" %*
) else (
    "%LOCALAPPDATA%\Programs\ModelPreview\ModelPreviewDiag.exe" %*
)
echo.
pause
