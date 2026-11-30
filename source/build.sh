#!/bin/sh
# Cross-compiles ModelPreview.dll (x64) with MinGW-w64. Fully static: no runtime DLLs needed.
set -e
cd "$(dirname "$0")"
mkdir -p build/win
CC=x86_64-w64-mingw32-gcc-posix
CXX=x86_64-w64-mingw32-g++-posix
FLAGS="-O2 -DNDEBUG -D_WIN32_WINNT=0x0601 -DWINVER=0x0601 -DPUGIXML_NO_XPATH -DPUGIXML_NO_EXCEPTIONS -DPUGIXML_NO_STL -ffunction-sections -fdata-sections"
$CC $FLAGS -c src/thirdparty/ufbx.c -o build/win/ufbx.o
$CXX $FLAGS -std=c++17 -Wall -Wno-unused-function -c src/model.cpp -o build/win/model.o
$CXX $FLAGS -std=c++17 -Wall -Wno-unused-function -c src/render.cpp -o build/win/render.o
$CXX $FLAGS -std=c++17 -Wall -Wno-unused-function -c src/loader_gltf.cpp -o build/win/loader_gltf.o
$CXX $FLAGS -std=c++17 -Wall -Wno-unused-function -c src/loader_dae.cpp -o build/win/loader_dae.o
$CXX $FLAGS -std=c++17 -Os -c src/thirdparty/pugixml.cpp -o build/win/pugixml.o
$CXX $FLAGS -std=c++17 -Wall -Wno-unused-function -c src/shellext.cpp -o build/win/shellext.o
x86_64-w64-mingw32-windres src/version.rc -O coff -o build/win/version.o
$CXX -shared -static -static-libgcc -static-libstdc++ -o build/win/ModelPreview.dll \
    build/win/shellext.o build/win/model.o build/win/render.o build/win/loader_gltf.o build/win/loader_dae.o build/win/pugixml.o build/win/ufbx.o build/win/version.o src/ModelPreview.def \
    -lole32 -loleaut32 -luuid -lshlwapi -lshell32 -lgdi32 -luser32 -ladvapi32 -Wl,--gc-sections -s
echo "Built build/win/ModelPreview.dll"
x86_64-w64-mingw32-windres src/version.rc -O coff -o build/win/version_exe.o
$CXX $FLAGS -std=c++17 -Wall -municode -static -static-libgcc -static-libstdc++ -o build/win/ModelPreviewDiag.exe src/diag.cpp \
    build/win/version_exe.o -lole32 -loleaut32 -luuid -lshlwapi -lshell32 -lgdi32 -luser32 -ladvapi32 -lcomdlg32 -lversion -s
echo "Built build/win/ModelPreviewDiag.exe"
