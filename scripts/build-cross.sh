#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio
# Compilación cruzada (Linux -> Windows x64) usada para v0.1.0 y v0.2.0.
# Requisitos: mingw-w64, python3 + pefile, git; cabeceras de OBS 32.0.0; obs.dll y obs-frontend-api.dll de OBS 32.2.2
# (solo para generar las bibliotecas de importación). El plugin se compila contra libobs 32.0.0.
set -euo pipefail
OBS_HDR=${OBS_HDR:-third_party/obs-32.0.0}     # contiene libobs/ y frontend/api/
IMPLIB=${IMPLIB:-build/implib}                 # libobs.a y libobs-frontend-api.a (dlltool desde los .def)
OUT=${OUT:-build/win64}
mkdir -p "$OUT" build/inc
printf '#pragma once\n#define OBS_RELEASE_CANDIDATE 0\n#define OBS_BETA 0\n' > build/inc/obsconfig.h
x86_64-w64-mingw32-gcc -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -shared \
  -o "$OUT/ai-viral-clips.dll" plugin/src/aivc-plugin.c plugin/src/aivc-capture.c plugin/src/aivc-dock.c plugin/src/aivc-reaction.c plugin/src/aivc-vcanvas.c -I build/inc -I "$OBS_HDR/libobs" -I "$OBS_HDR/frontend/api" \
  -L "$IMPLIB" -lobs -lobs-frontend-api -lshell32 -lwinmm -lole32 -luuid -lgdi32 -lcrypt32 -static-libgcc -Wl,-Bstatic -lpthread -Wl,--exclude-libs,ALL -s
# detector de rostros con AVX2 (el motor comprueba la CPU antes de usarlo)
mkdir -p build/fd
for f in engine/src/facedetect/*.cpp; do
  x86_64-w64-mingw32-g++ -std=c++17 -O3 -mavx2 -mfma -D_ENABLE_AVX2 -c "$f" -o "build/fd/$(basename "$f" .cpp).o"
done
x86_64-w64-mingw32-g++ -std=c++17 -O2 -Wall -municode -I engine/src/facedetect -o "$OUT/aivc-engine.exe" \
  engine/src/main.cpp build/fd/*.o -static -static-libgcc -static-libstdc++ -s -lbcrypt -lurlmon -lwinmm
# Panel del Creador (servidor local + interfaz web)
x86_64-w64-mingw32-g++ -std=c++17 -O2 -municode -mwindows -D_WIN32_WINNT=0x0A00 -o "$OUT/aivc-studio.exe" \
  studio/src/studio.cpp studio/src/net.cpp studio/src/publish.cpp studio/src/jarvis_ai.cpp studio/src/jarvis_platform.cpp studio/src/jarvis_gemini.cpp -static -static-libgcc -static-libstdc++ -s \
  -lws2_32 -lwinhttp -lcrypt32 -lbcrypt -lcomdlg32 -lshell32 -lole32 -loleaut32 -luuid -lwinmm -lwindowscodecs
# ventana nativa para arrastrar / copiar vídeos (respaldo del arrastre desde el panel)
x86_64-w64-mingw32-g++ -std=c++17 -O2 -municode -mwindows -o "$OUT/aivc-dragtile.exe" tools/dragtile/dragtile.cpp -s \
  -static -static-libgcc -static-libstdc++ -lole32 -lshell32 -luuid -lgdi32 -lcomctl32
# AI Reaction Studio: motor de visión (manos, gestos, rostro, expresiones) — ONNX Runtime se carga en tiempo de ejecución
x86_64-w64-mingw32-g++ -std=c++17 -O2 -municode -I third_party/onnxruntime/include -I engine/src/facedetect -o "$OUT/aivc-vision.exe" \
  vision/src/vision.cpp build/fd/*.o -static -static-libgcc -static-libstdc++ -s
rm -rf "$OUT/web" && cp -r studio/web "$OUT/web"
echo "Listo: $OUT"
