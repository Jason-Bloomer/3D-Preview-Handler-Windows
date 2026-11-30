@echo off
setlocal
title 3D Model Preview - Explorer trace
rem Uses Microsoft's Process Monitor to record what Explorer does when you click a model,
rem then saves a filtered report (ModelPreview-trace.txt) to your Desktop. Needs admin rights.
set "MP_PS1=%~dp0capture-trace.ps1"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$q=[char]34; Start-Process powershell -Verb RunAs -ArgumentList ('-NoProfile -ExecutionPolicy Bypass -File ' + $q + $env:MP_PS1 + $q)" <nul
