@echo off
setlocal EnableExtensions
title 3D Model Preview - Unblock downloaded models

rem ---------------------------------------------------------------------------
rem  Since the October 2025 Windows security update, Explorer refuses to preview
rem  ANY file that carries the "downloaded from the internet" mark, showing
rem  "The file you are attempting to preview could harm your computer".
rem
rem  Drag a folder onto this script (or run it from inside a folder) to remove
rem  that mark from the model (.fbx .obj .stl .gltf .glb .bin .dae .mtl) and texture files in it and all
rem  subfolders. Nothing else is touched.
rem ---------------------------------------------------------------------------

set "TARGET=%~1"
if "%TARGET%"=="" set "TARGET=%CD%"
if not exist "%TARGET%\" (
    echo "%TARGET%" is not a folder. Drag a folder onto this script.
    pause
    exit /b 1
)

echo Unblocking model and texture files under:
echo     %TARGET%
powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "$ext = '.fbx','.obj','.stl','.gltf','.glb','.bin','.dae','.mtl','.png','.jpg','.jpeg','.tga','.bmp','.psd','.dds';" ^
  "$files = Get-ChildItem -LiteralPath $env:TARGET -Recurse -File -ErrorAction SilentlyContinue | Where-Object { $ext -contains $_.Extension.ToLower() };" ^
  "$n = 0; foreach ($f in $files) { if (Get-Item -LiteralPath $f.FullName -Stream Zone.Identifier -ErrorAction SilentlyContinue) { Unblock-File -LiteralPath $f.FullName; $n++ } };" ^
  "Write-Host ('Unblocked ' + $n + ' file(s).')"

echo.
echo Note: Explorer caches the blocked state. If a preview still shows the warning,
echo restart Explorer (or sign out and back in).
pause
exit /b 0
