# Records exactly what Explorer does when you select models in the preview pane, using Microsoft
# Sysinternals Process Monitor, plus the registry keys involved for .fbx / .obj / .stl.
# Output: ModelPreview-trace.zip on your Desktop.
# Run via capture-trace.cmd (Process Monitor needs admin rights).
$ErrorActionPreference = 'Stop'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$dir = Join-Path $env:TEMP 'ModelPreviewTrace'
New-Item -ItemType Directory -Force -Path $dir | Out-Null
$pm  = Join-Path $dir 'Procmon64.exe'
$pml = Join-Path $dir 'trace.pml'
$csv = Join-Path $dir 'trace.csv'
$txt = Join-Path $dir 'ModelPreview-trace.txt'
$regTxt = Join-Path $dir 'ModelPreview-registry.txt'
$zip = Join-Path ([Environment]::GetFolderPath('Desktop')) 'ModelPreview-trace.zip'

# ---------------------------------------------------------------------------------------------
# 1) Registry snapshot for the three extensions (fbx fails, stl works -> compare)
# ---------------------------------------------------------------------------------------------
$reg = New-Object System.Collections.Generic.List[string]
function Dump-Key([string]$key) {
    $tmp = Join-Path $dir 'k.reg'
    Remove-Item $tmp -ErrorAction SilentlyContinue
    & reg.exe export $key $tmp /y 2>$null | Out-Null
    if (Test-Path $tmp) {
        $reg.Add(";;;;; $key")
        Get-Content -LiteralPath $tmp | Where-Object { $_ -ne 'Windows Registry Editor Version 5.00' } | ForEach-Object { $reg.Add($_) }
    } else {
        $reg.Add(";;;;; $key  (does not exist)")
    }
    $reg.Add('')
}
$progids = @{}
foreach ($ext in '.fbx', '.obj', '.stl') {
    Dump-Key "HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\$ext"
    foreach ($root in 'HKCU', 'HKLM') {
        Dump-Key "$root\Software\Classes\$ext"
        Dump-Key "$root\Software\Classes\SystemFileAssociations\$ext"
    }
    foreach ($p in @(
        (Get-ItemProperty -LiteralPath "HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\$ext\UserChoice" -ErrorAction SilentlyContinue).ProgId,
        (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\$ext" -ErrorAction SilentlyContinue).'(default)')) {
        if ($p) { $progids[$p] = 1 }
    }
}
foreach ($p in $progids.Keys) {
    foreach ($root in 'HKCU', 'HKLM') { Dump-Key "$root\Software\Classes\$p" }
}
Dump-Key 'HKCU\Software\Microsoft\Windows\CurrentVersion\Shell Extensions\Cached'
$reg.Add(';;;;; 3D-related AppX packages installed:')
try {
    Get-AppxPackage | Where-Object { $_.Name -match '3D|Print|Paint|Mixed' } | ForEach-Object { $reg.Add("  $($_.Name) $($_.Version) $($_.PackageFamilyName)") }
} catch { $reg.Add("  (Get-AppxPackage failed: $_)") }
$reg | Set-Content -LiteralPath $regTxt -Encoding UTF8
Write-Host "Registry snapshot saved ($($reg.Count) lines)."

# ---------------------------------------------------------------------------------------------
# 2) Process Monitor capture
# ---------------------------------------------------------------------------------------------
if (-not (Test-Path $pm)) {
    Write-Host 'Downloading Process Monitor from live.sysinternals.com ...'
    Invoke-WebRequest -UseBasicParsing -Uri 'https://live.sysinternals.com/Procmon64.exe' -OutFile $pm
}
Remove-Item $pml, $csv, $txt -ErrorAction SilentlyContinue

Write-Host ''
Write-Host '  BEFORE pressing ENTER: open an Explorer window on the folder containing your FBX'
Write-Host '  (with an STL in the same folder if possible), preview pane open, NOTHING selected.'
[void](Read-Host '  Press ENTER to start recording')
Start-Process -FilePath $pm -ArgumentList '/AcceptEula', '/Quiet', '/Minimized', '/BackingFile', ('"' + $pml + '"')
Start-Sleep -Seconds 5
Write-Host ''
Write-Host '  >> RECORDING. Now: click the FBX once and wait ~3 seconds,'
Write-Host '  >> then click the STL once and wait ~3 seconds,'
Write-Host '  >> then come back here and press ENTER.'
[void](Read-Host)

Write-Host 'Stopping capture ...'
Start-Process -FilePath $pm -ArgumentList '/Terminate' -Wait
Start-Sleep -Seconds 2
Write-Host 'Converting (this can take a few minutes) ...'
Start-Process -FilePath $pm -ArgumentList '/AcceptEula', '/Quiet', '/OpenLog', ('"' + $pml + '"'), '/SaveAs', ('"' + $csv + '"') -Wait

$keep = 'ShellEx|\\CLSID\\|\\AppID\\|PreviewHandlers|Shell Extensions|FileExts|\.fbx|\.stl|\.obj|FBXFile|AppX|prevhost|ModelPreview|Process Create|Process Start|Process Exit|Load Image|PerceivedType|Unknown|AllFilesystemObjects|\\\*\\|Policies'
$drop = 'RegCloseKey|Process Profiling|HandleTags|\\cmdfile\\|batfile|Thread Create|Thread Exit'
$header = (Get-Content -LiteralPath $csv -TotalCount 1)
$lines = Select-String -LiteralPath $csv -Pattern $keep | Where-Object { $_.Line -notmatch $drop } | ForEach-Object { $_.Line }
$rows = ConvertFrom-Csv -InputObject (@($header) + $lines) |
    Where-Object { $_.'Process Name' -match '^(explorer|prevhost|dllhost|svchost)\.exe$' }

$out = New-Object System.Collections.Generic.List[string]
$out.Add("ModelPreview Explorer trace - $(Get-Date)")
$out.Add("Events kept: $(@($rows).Count)")
$out.Add('')
foreach ($r in $rows) {
    $out.Add(('{0} {1}[{2}] {3} | {4} | {5} | {6}' -f $r.'Time of Day', $r.'Process Name', $r.PID, $r.Operation, $r.Path, $r.Result, $r.Detail))
}
$out | Set-Content -LiteralPath $txt -Encoding UTF8
Remove-Item $zip -ErrorAction SilentlyContinue
Compress-Archive -LiteralPath $txt, $regTxt -DestinationPath $zip
Write-Host ''
Write-Host "Saved: $zip  ($($out.Count) trace lines)"
Write-Host 'Please send that zip file.'
Start-Process explorer.exe -ArgumentList ('/select,"' + $zip + '"')
Read-Host 'Press ENTER to close'
