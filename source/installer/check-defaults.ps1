# Warns about model file types whose default app is a Store (AppX) app such as 3D Viewer.
# Explorer takes the preview handler from such an app's package; if that package declares a
# broken previewer (3D Viewer does), the preview pane says "This file can't be previewed".
$exts = '.fbx', '.obj', '.stl', '.gltf', '.glb', '.dae'
$viewer = $null
try { $viewer = Get-AppxPackage -Name Microsoft.Microsoft3DViewer -ErrorAction SilentlyContinue } catch { }
$hits = @()
foreach ($e in $exts) {
    $key = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\$e\UserChoice"
    $p = (Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue).ProgId
    if ($p -and $p -like 'AppX*') { $hits += $e }
}
if ($hits.Count -gt 0 -and $viewer) {
    Write-Host ''
    Write-Host '  NOTE: these file types open with a Store app by default:' ($hits -join ', ')
    Write-Host '  Microsoft 3D Viewer is installed, and when it is the default app Explorer uses its'
    Write-Host '  (non-working) previewer instead of this one. If one of them shows'
    Write-Host '  "This file can''t be previewed": right-click such a file > Open with >'
    Write-Host '  Choose another app > pick any desktop app > tick "Always use this app".'
    Write-Host '  (Or uninstall 3D Viewer from Settings > Apps.)'
}
