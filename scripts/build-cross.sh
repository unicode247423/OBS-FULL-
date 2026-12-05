#!/usr/bin/env bash
# Compilación cruzada (Linux -> Windows x64) usada para v0.1.0.
# Requisitos: mingw-w64, python3 + pefile, git; cabeceras de OBS 32.0.0; obs.dll y obs-frontend-api.dll de OBS 32.2.2
# (solo para generar las bibliotecas de importación). El plugin se compila contra libobs 32.0.0.
set -euo pipefail
OBS_HDR=${OBS_HDR:-third_party/obs-32.0.0}     # contiene libobs/ y frontend/api/
IMPLIB=${IMPLIB:-build/implib}                 # libobs.a y libobs-frontend-api.a (dlltool desde los .def)
OUT=${OUT:-build/win64}
mkdir -p "$OUT" build/inc
printf '#pragma once\n#define OBS_RELEASE_CANDIDATE 0\n#define OBS_BETA 0\n' > build/inc/obsconfig.h
x86_64-w64-mingw32-gcc -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -shared \
  -o "$OUT/ai-viral-clips.dll" plugin/src/aivc-plugin.c -I build/inc -I "$OBS_HDR/libobs" -I "$OBS_HDR/frontend/api" \
  -L "$IMPLIB" -lobs -lobs-frontend-api -lshell32 -static-libgcc -Wl,-Bstatic -lpthread -Wl,--exclude-libs,ALL
x86_64-w64-mingw32-g++ -std=c++17 -O2 -Wall -municode -o "$OUT/aivc-engine.exe" engine/src/main.cpp \
  -static -static-libgcc -static-libstdc++ -lbcrypt -lurlmon
echo "Listo: $OUT"
