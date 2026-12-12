#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio
# Monta el árbol del instalador y genera AIViralClips-<versión>-Instalador.exe con NSIS (makensis).
# Necesita: build/win64 (scripts/build-cross.sh), FFmpeg + whisper-cli (TOOLS), modelos (MODELS), ONNX Runtime DirectML (ORT).
set -euo pipefail
VERSION=${VERSION:-0.12.1}
REPO=$(cd "$(dirname "$0")/../.." && pwd)
: "${TOOLS:?carpeta con ffmpeg.exe, ffprobe.exe, sus DLL y whisper-cli.exe}"
: "${MODELS:?carpeta con ggml-base.bin y los tres .onnx}"
: "${ORT:?carpeta con onnxruntime.dll, onnxruntime_providers_shared.dll y DirectML.dll}"
: "${LICENSES:?carpeta con las licencias de terceros}"
W=$(mktemp -d); R=$W/root
mkdir -p $R/engine/{tools,models,vision,fonts,web,sfx,LICENSES} $R/plugin/data
cp "$REPO"/build/win64/{aivc-engine,aivc-studio,aivc-vision,aivc-dragtile}.exe $R/engine/
cp "$TOOLS"/* $R/engine/tools/; cp "$MODELS"/* $R/engine/models/; cp "$ORT"/*.dll $R/engine/vision/
cp "$REPO"/engine/fonts/* $R/engine/fonts/; cp "$REPO"/build/win64/web/* $R/engine/web/; cp "$LICENSES"/* $R/engine/LICENSES/
g++ -std=c++17 -O2 -I "$REPO/engine/src" "$REPO/packaging/windows/gen-sfx.cpp" -o $W/gen-sfx && $W/gen-sfx $R/engine/sfx
cp "$REPO"/build/win64/ai-viral-clips.dll $R/plugin/; cp -r "$REPO"/plugin/data/* $R/plugin/data/
cp "$REPO"/packaging/windows/{LEEME.txt,TERCEROS.txt} $R/
# página de licencia del instalador: licencia del proyecto + aviso del plugin (GPL) + terceros
{ cat "$REPO"/LICENSE; printf '\n\n================================================================================\n\n'; head -8 "$REPO"/plugin/LICENSE; printf '(Texto completo de la GPL-2.0: carpeta del plugin, archivo LICENSE.)\n\n================================================================================\n\n'; cat "$REPO"/packaging/windows/TERCEROS.txt; } | sed 's/$/\r/' > $R/LICENCIA.txt
cp "$REPO"/plugin/LICENSE $R/plugin/LICENSE
cp "$REPO"/packaging/windows/{aivc-installer.nsi,aivc.ico,wizard.bmp,header.bmp} $W/
mkdir -p $W/out && (cd $W && makensis -V2 -DVERSION=$VERSION aivc-installer.nsi)
mkdir -p "$REPO/dist" && cp $W/out/*.exe "$REPO/dist/" && ls -la "$REPO/dist"
