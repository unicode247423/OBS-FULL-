# PRO Vertical

Segundo lienzo de OBS (1080×1920) que se compone, se dibuja y se graba **a la vez** que el lienzo principal
(1920×1080), dentro del mismo `ai-viral-clips.dll`. Rama `pro-vertical`. Requiere OBS 31.1+ (probado contra 32.2.2) y
la compilación MSVC + Qt6 (`msvc/`).

## Arquitectura

| Archivo | Lenguaje | Qué hace |
| --- | --- | --- |
| `plugin/src/pv-core.c/.h` | C | Lienzo «PRO Vertical» (API de lienzos de libobs), transición propia, vídeo, escenas, colocación, escenas enlazadas, ajustes, cierre ordenado |
| `plugin/src/pv-outputs.c/.h` | C | Grabación (MP4 fragmentado) y transmisión (RTMP) verticales con codificador propio sobre `obs_canvas_get_video()`; clave cifrada con DPAPI |
| `plugin/ui/pv-ui.cpp/.h` | C++/Qt6 | Paneles nativos: «PRO Vertical» (vista previa editable + Activar / Grabar / Directo / ajustes), «Escenas verticales», «Fuentes verticales», «Transiciones verticales» |
| `plugin/src/aivc-plugin.c` | C | Llama al motor al cargar, en cada evento de OBS (antes que el búfer de clips) y al descargar |

Ajustes: `plugin_config/ai-viral-clips/pro-vertical.json` y `pro-vertical-salidas.json`; clave: `pro-vertical-clave.bin`
(cifrada, nunca se registra). El lienzo y sus escenas los guarda OBS en la colección de escenas.

## Reglas contra la pantalla negra (aplicadas)

1. Lienzo con banderas `PROGRAM` (activar + mezclar audio + referencia a escenas).
2. Transición en el canal 0 **antes** del vídeo, con `obs_source_inc_showing` + `obs_source_inc_active`.
3. Vídeo del lienzo encendido si OBS lo restaura sin él (`obs_canvas_has_video`); si hay salidas activas se pausa el
   búfer de clips un instante (OBS se niega con salidas activas: `obs_canvas_reset_video` → `obs_video_active()`).
4. Escenas y fuentes solo con el vídeo encendido; reparación de fuentes guardadas con tamaño 0.
5. Vista previa con `obs_canvas_render` y sRGB lineal (nunca la textura del lienzo).
6. Un solo CRT (MSVC `/MD`, el de libobs).

## Atribución (GPL-2.0)

El orden de arranque, `SwapTransition`, el dibujo de la vista previa y el flujo de grabación/transmisión toman como
referencia **Aitum Vertical Canvas 1.6.9** (Copyright Aitum, GPL-2.0, https://github.com/Aitum/obs-vertical-canvas,
commit `2dd3e86a1754`). `pv_swap_transition` (pv-core.c) es una adaptación en C de `CanvasDock::SwapTransition`,
hecha el 2026-12-12. El resto es código propio. Por incluir código derivado de GPL-2.0, el `ai-viral-clips.dll` de esta
rama se distribuye bajo **GPL-2.0**. No se usa el nombre ni el logotipo de Aitum y no depende de que esté instalado.

## Estado

Ver el informe de pruebas en el chat / `docs/changelog.md` al cerrar la etapa. Nada se declara terminado sin prueba
en el OBS portátil de laboratorio.
