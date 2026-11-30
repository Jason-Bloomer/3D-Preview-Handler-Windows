# 3D Model Preview for Windows Explorer (FBX · OBJ · STL · glTF/GLB · DAE)

Adds two things to Windows Explorer:

* **Preview pane**: click an `.fbx`, `.obj`, `.stl`, `.gltf`, `.glb` or `.dae` file with the preview pane open (Alt+P) and you get an interactive 3D view you can rotate, zoom and pan, with model stats.
* **Thumbnails**: in Medium / Large / Extra large icon views, model files show a rendered picture of the model instead of a generic icon.

It's a single self-contained 64-bit DLL. It needs no GPU drivers, .NET, or runtimes. It renders on the CPU, so it also works over Remote Desktop and in VMs.

**Testing status:** the DLL, its rendering, the registry entries it writes, and the install/uninstall scripts have been tested under Wine. Explorer's preview host (`prevhost.exe`) doesn't exist outside real Windows, so that last link is only verified by `diagnose.cmd` on your machine.

![Preview pane screenshots](screenshots/preview.png)

---

## Install

1. Extract the zip anywhere.
2. Double-click **`install.cmd`** and approve the Windows admin prompt. It installs machine-wide to `C:\Program Files\ModelPreview`. If you decline the prompt, it falls back to a per-user install.
3. Answer **Y** when it asks to restart Explorer.

Then open a folder with models, press **Alt+P** to show the preview pane, and click a model.

Version 1.2 automatically removes any earlier v1.0 or v1.1 install. It also removes a broken 32-bit .NET `FbxPreviewHandler` (`{E70E8B17-…}`) left over from an earlier attempt, after saving `.reg` backups to `C:\Program Files\ModelPreview\backup\`.

Version 1.2 runs in Windows' standard low-integrity preview host (`prevhost.exe`), the same one the built-in text and image previewers use. Earlier versions opted out of it.

## If nothing shows up: run the diagnostic

Drag the FBX that won't preview onto **`diagnose.cmd`**, or run it and pick the file. It saves **`ModelPreview-diagnostics.txt`** to your Desktop and opens it. Here's what it checks:

* Whether the DLL is registered, whether it exists, and whether Windows lets it load. Smart App Control, Defender quarantine and App Control blocks all show up here.
* Which preview and thumbnail handler **Windows itself resolves** for `.fbx` / `.obj` / `.stl` and for your specific file, plus every registry key involved.
* Whether the file carries the "downloaded from the internet" mark, which Explorer refuses to preview since the October 2025 update.
* Thumbnail generation through Explorer's own thumbnail pipeline.
* Starting the preview handler **in-process**, and then **inside `prevhost.exe`** (the process Explorer runs preview handlers in). A test window shows the result, so you can see with your own eyes whether it renders.
* Code-integrity, Defender and crash events that mention the DLL or `prevhost.exe`.
* The DLL's own log, `%LOCALAPPDATA%\ModelPreview\log.txt`. Every process that loads the DLL writes a line, as does every call Explorer makes into it. If you click an FBX in Explorer and no `prevhost.exe` line appears there, Explorer never asked for this handler.

Send that report back and the actual failure point will be in it.

## If Explorer still says "This file can't be previewed": run the trace

Run **`capture-trace.cmd`** and approve the admin prompt. It downloads Microsoft's Process Monitor from `live.sysinternals.com` and records while you click a model. It saves **`ModelPreview-trace.txt`** to your Desktop, filtered down to what Explorer read from the registry and which processes it launched for the preview. That's the ground truth of Explorer's decision.


## Preview pane controls

| Action | Control |
|---|---|
| Rotate | Left-drag (or arrow keys) |
| Pan | Right-drag, middle-drag, or Shift+left-drag |
| Zoom | Mouse wheel (or + / -) |
| Reset view | Double-click (or R / Home) |
| Wireframe on/off | W |
| Ground grid on/off | G |
| Textures on/off | T |
| Info overlay on/off | I |

Click inside the preview once to give it keyboard and mouse-wheel focus.

The overlay shows the format and version (e.g. *FBX 7.4 binary*), the exporting application, triangle and vertex counts, mesh, material and texture counts, real-world dimensions, and bones and animations when present.

## What gets rendered

* **FBX**: binary and ASCII, FBX 2006 (6.x) through 7.7. The whole scene is rendered with node transforms and instancing.
  Unreal-style collision meshes (`UCX_`, `UBX_`, `USP_`, `UCP_`) are hidden, and only LOD0 is shown when LODs are present (LOD groups or `_LOD1`-style names). The overlay tells you what was hidden.
* **OBJ**: including `.mtl` material colors and textures.
* **STL**: binary and ASCII. Z-up is converted to Y-up, so models stand upright.
* **glTF 2.0 / GLB**: embedded (GLB), external `.bin`, and base64 data buffers. Rigged characters are shown in their rest pose (skinning applied). Includes vertex colors, alpha-cutout materials, `KHR_texture_transform`, and quantized meshes. Files compressed with Draco or meshoptimizer show a clear message instead of a model; so do glTF 1.0 files.
* **COLLADA (.dae)**: 1.4 and 1.5, UTF-8 or UTF-16. Supports triangles, polylists, polygons (concave ones triangulated correctly), strips and fans; node hierarchies, instanced nodes, and skinned/morphed meshes (bind pose); material colors and textures; and units and Z-up/Y-up. Collada vertex colors are ignored (like FBX), because games often use them as masks.
* **Materials**: the base/diffuse color and the base-color texture. The texture can be embedded (FBX, GLB) or an external PNG / JPG / TGA / BMP / PSD / DDS (BC1-BC5, BC7, uncompressed). WebP and KTX2/Basis textures (rare in glTF) aren't decoded; those surfaces show their base color.
* **Missing external textures** are searched for by file name next to the model and in common folders (`Textures/`, `../Textures/`, `textures/`, `Images/`, `<name>.fbm/`, ...). Other extensions are tried too, so a reference to `wood.psd` will find `wood.png` or `wood.dds`. This means FBX files exported with absolute paths from someone else's machine (`D:\Artist\...`) still find their textures in a normal project layout.
* **Lighting** is studio-style, two-sided (flipped normals still look right), with smooth or flat shading as authored.

Files with no geometry (animation-only or skeleton-only FBX) show a short explanation in the preview pane and the normal icon as a thumbnail.

## Known causes of "no preview"

These are confirmed reasons, but the diagnostic is the way to find out which one applies to you:

* **Downloaded files.** Since the October 2025 Windows security update, Explorer refuses to preview files marked as downloaded from the internet and shows "The file you are attempting to preview could harm your computer". Drag the asset folder onto **`unblock-models.cmd`**, or use Properties → **Unblock**, then restart Explorer.
* **Microsoft 3D Viewer as the default app.** If a type's default app is 3D Viewer, Explorer uses 3D Viewer's previewer, which doesn't work, and shows "This file can't be previewed". This can affect `.fbx`, `.obj`, `.glb` and `.gltf`. The installer lists any affected types. To fix one: right-click such a file → Open with → Choose another app → pick any desktop app → tick "Always use this app". Or uninstall 3D Viewer.
* **Smart App Control.** When it's set to *On*, it blocks unsigned DLLs, and this one is unsigned.
* **The setting.** Folder Options → View → "Show preview handlers in preview pane" must be ticked.

`.obj` is also the extension of C/C++ compiler object files. Those are detected and keep their normal icon.

## Known limitations

* **Thumbnails use embedded textures only.** Windows runs thumbnail handlers in a sandbox and hands them the file contents without the file's location, so external textures can't be found. The preview pane gets the real path and loads them. For the same reason, OBJ thumbnails don't get `.mtl` colors, and a `.gltf` whose geometry is in a separate `.bin` file gets no thumbnail (it keeps the normal icon). The preview pane handles all of these. GLB files are self-contained and get full thumbnails.
* Static display only: skinned meshes appear in their bind pose, and there is no animation playback.
* Materials are approximated by base color and texture. Normal, roughness and other maps are not used.
* x64 Windows 10/11 only. ARM64 Windows isn't supported by this build. 32-bit programs' file dialogs won't show thumbnails.
* Very heavy meshes (millions of triangles) take a moment to load. Rotation drops to a lower resolution while dragging to stay responsive, then sharpens when you let go.

## Uninstall

Run `uninstall.cmd`. A copy is placed in the install folder. Any thumbnail or preview handler that another program had registered for these file types is restored.

## Technical details

* COM registration machine-wide under `HKLM\Software\Classes` (when installed with admin rights) and per-user under `HKCU\Software\Classes`:
  * Preview handler `{6A221071-183C-4B98-BE7F-A9BAFC92137A}` runs in Windows' standard `prevhost.exe` surrogate.
  * Thumbnail provider `{6B3343D6-7176-456B-8B7F-D61DFD79F8FA}` runs isolated in `dllhost.exe`, as Windows requires.
* Handlers are registered on the extension key, under `SystemFileAssociations\<ext>`, **and** on whichever ProgID currently owns the extension, including your "Open with" choice. If another app owns `.fbx`, Windows ignores handlers on the plain `.fbx` key, so the ProgID registration matters.
* FBX/OBJ parsing uses [ufbx](https://github.com/ufbx/ufbx). Textures are decoded with [stb_image](https://github.com/nothings/stb) and [bcdec](https://github.com/iOrange/bcdec). All are MIT or public domain; see `THIRD_PARTY_NOTICES.txt`.
* Rendering is a multithreaded CPU rasterizer (visibility buffer, then per-pixel shading with exact perspective-correct attributes), with 2×2 or 3×3 supersampling and transparent-background thumbnails.

### Building from source

The sources are in `source/`. On Linux or WSL with MinGW-w64:

```sh
sudo apt install mingw-w64
./build.sh                # -> build/win/ModelPreview.dll
```

The build is fully static, so the DLL depends only on standard Windows system DLLs. `test/native_render.cpp` renders models to PNG on Linux with the same loader and renderer. `test/harness.cpp` is a Windows exe that drives the DLL the way Explorer does.
