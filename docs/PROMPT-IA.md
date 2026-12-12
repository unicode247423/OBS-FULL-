# Prompt maestro para IAs — PRO para OBS Studio

> Copia este documento completo como primer mensaje a cualquier IA (Claude, ChatGPT, Gemini…) que vaya a trabajar
> en el proyecto. Explica qué es, cómo está construido, cómo se compila y prueba, y las reglas que hay que respetar.
> Mantenlo al día: si cambias la arquitectura o añades una función importante, actualiza este archivo en el mismo cambio.

---

## 1. Quién eres y qué proyecto es

Vas a trabajar en **PRO para OBS Studio** (antes llamado «AI Viral Clips»), un complemento gratuito para OBS Studio en
Windows creado por **Nathanael Diaz (República Dominicana)**. Su misión: que los creadores de contenido tengan
herramientas profesionales **gratis, sin pagarle nada a nadie**.

Qué hace:

- **Clips virales automáticos con IA**: búfer continuo de los últimos minutos, detección de momentos (audio, voz,
  cara, gestos), transcripción con whisper.cpp y edición automática a 9:16 con subtítulos, cortes, zooms y efectos.
- **Producción en vivo** (Director en Vivo): cambia de escena según la voz, el audio del juego y la cara; intro,
  transiciones propias, memes, sonidos y cierre dentro de la grabación o el directo.
- **Lienzo vertical 9:16** a la vez que el horizontal (API de lienzos de OBS 31.1+), con escenas propias, vista previa
  flotante, grabación y directo verticales.
- **Render PRO**: mejora una grabación o un clip bajo demanda (voz, volumen −14 LUFS, luz, color, ruido, nitidez,
  reescalado, NVENC/AMF/QSV/x264).
- **Espacio**: uso de disco por tipo de vídeo, borrado a la Papelera o definitivo, limpieza automática opcional.
- **Extras**: Panel del Creador (web local), JARVIS AI (Gemini u OpenAI con la clave del usuario), control con gestos
  de la mano, Reaction Studio, publicación con APIs oficiales.

Repositorio: https://github.com/unicode247423/OBS-FULL- · Donaciones: PayPal a numero2474@gmail.com.
La interfaz y los textos para el usuario van **en español**.

## 2. Reglas que debes respetar siempre

1. **Nunca borres, sobrescribas ni alteres** grabaciones, clips, másteres, bibliotecas ni archivos del usuario sin su
   confirmación explícita o una regla que él mismo haya activado.
2. **No toques el OBS principal del usuario** para probar: usa un OBS portátil de laboratorio. Una compilación sin
   probar nunca va directa a producción.
3. **No afirmes que algo funciona sin comprobarlo.** Compilar no es probar; una interfaz no es una función hecha.
   No inventes cifras de rendimiento: mide CPU, memoria y latencia reales.
4. **No dupliques componentes** (modelos, motores, funciones) ni sustituyas algo que funciona sin una razón técnica
   demostrable. Antes de crear, busca si ya existe (ejemplo real: «Ocultar OBS de la captura» ya existía en
   `aivc-capture.c` y se duplicó por error).
5. **El trabajo pesado va fuera de OBS**: el plugin solo coordina; motor, panel y visión son procesos aparte.
6. **Claves y secretos**: se guardan cifrados con DPAPI; nunca en el código, en los registros, en la interfaz ni en
   las órdenes entre procesos.
7. **No publiques, transmitas ni gastes dinero** en nombre del usuario sin su autorización.
8. **No cambies la escena activa ni empieces/detengas grabaciones** salvo funciones que el usuario activó
   (Director en Vivo, «Terminar con despedida», grabación vertical sincronizada).
9. **Compatibilidad**: el plugin debe cargar en OBS 30 a 33. Lo que solo existe en versiones nuevas (lienzos 31.1+,
   `obs_sceneitem_set_bounds_crop`…) se busca en tiempo de ejecución con `GetProcAddress`.
10. **Licencias**: respeta la sección 7. No copies código de terceros incompatible.
11. **Marca**: no uses «OBS» como nombre propio del producto. «PRO para OBS Studio» está bien; «OBS PRO» no.

## 3. Arquitectura

Cuatro programas que se comunican **sin enlazarse entre sí**:

```
OBS Studio ──carga──► ai-viral-clips.dll (plugin, C11, GPL-2.0)
                         │  búfer, detección, Director en Vivo, lienzo vertical, JARVIS (acciones en OBS)
                         │
        memoria compartida (órdenes)  +  archivos JSON de estado (%LOCALAPPDATA%\AIViralClips)
                         │
aivc-studio.exe ◄────────┘  Panel del Creador: servidor HTTP 127.0.0.1:17860 + web (studio/web)
   │                        también se ve DENTRO de OBS como panel acoplable («PRO para OBS Studio»)
   ├─► aivc-engine.exe   motor: FFmpeg + whisper.cpp, clips, Render PRO (--master), efectos de sonido
   └─► aivc-vision.exe   visión: manos, cara y expresiones (ONNX Runtime + DirectML)
```

- **Órdenes panel → plugin**: anillo de órdenes en memoria compartida definido en `shared/protocol/aivc_vision.h`
  (`AIVC_C_*`, texto de hasta 1024 bytes). El panel las envía con `studio_cmd()` en `studio/src/studio.cpp`.
  El plugin las procesa en `plugin/src/aivc-reaction.c` y ejecuta lo que toca la interfaz de OBS en el hilo de la
  interfaz (`obs_queue_task(OBS_TASK_UI, …)`).
- **Estado plugin → panel**: JSON en la carpeta de datos (`obs_status.json`, `live_state.json`, `live_events.json`,
  `vcanvas_state.json`, `vcanvas_preview.jpg`…), escritos de forma atómica (`*_safe`) cada segundo.
- **Configuración del Director**: `reaction_studio.json` (el panel la escribe y envía `reload`).
- **Capa en vivo**: una fuente de navegador transparente (`studio/web/live-overlay.html`) que muestra intro,
  transiciones, memes y reproduce sonidos; su audio va a OBS, así que entra en la grabación.

## 4. Mapa de archivos

| Ruta | Qué contiene |
|---|---|
| `plugin/src/aivc-plugin.c` | Entrada del plugin: búfer (`aivc_ring`), detectores de audio, captura continua, menú, eventos de OBS, `obs_status.json`. |
| `plugin/src/aivc-reaction.c` | Reaction Studio, visión por cámara, cola de órdenes del panel; incluye `aivc-moments`, `aivc-jarvis`, `aivc-voice`, `aivc-live` (`*.inc.c`). |
| `plugin/src/aivc-live.inc.c` | Director en Vivo (usa la lógica pura de `shared/live/aivc_live_logic.h`), efectos de producción. |
| `plugin/src/aivc-vcanvas.c` | Lienzo vertical: lienzo de OBS, escenas, transición, ventana flotante (`obs_display`), grabación/directo vertical, vista previa JPEG. |
| `plugin/src/aivc-capture.c` | Ocultar OBS de la captura (solo la ventana principal), encuadre automático, YouTube por enlace. |
| `plugin/src/aivc-dock.c` | Registra el panel acoplable (panel de navegador de OBS) que abre el Panel del Creador. |
| `studio/src/studio.cpp` | Servidor del panel: clips, biblioteca, publicación, JARVIS, Director, rutas `/api/*`. |
| `studio/src/studio_pro.inc.cpp` | Render PRO, Espacio, aviso al terminar de grabar, lienzo vertical (rutas), Soporte y versión. |
| `studio/web/` | Interfaz (HTML/CSS/JS sin dependencias, salvo three.js para el estudio 3D). |
| `engine/src/main.cpp` | Motor: análisis, detección de momentos, cortes, subtítulos, exportación. |
| `engine/src/master.hpp` | Render PRO adaptativo (analiza 8 fotogramas y corrige solo lo necesario). |
| `engine/src/sfx.hpp` | 27 efectos de sonido sintetizados (sin muestras de terceros). |
| `vision/src/` | Detección de manos, cara y expresiones. |
| `shared/` | Protocolos y lógica compartida (doble licencia). |
| `tests/live/test_live.c` | Pruebas de la lógica del Director (`gcc -std=c11 -I shared/live tests/live/test_live.c && ./a.out`). |
| `packaging/windows/` | Instalador NSIS, LEEME, avisos de terceros. |
| `docs/adr/` | Decisiones de diseño. `docs/changelog.md`: registro de cambios. |

## 5. Compilar, empaquetar y probar

Se compila de forma cruzada con MinGW-w64 (sirve Linux):

```bash
OBS_HDR=/ruta/obs-studio IMPLIB=/ruta/implib bash scripts/build-cross.sh          # → build/win64
TOOLS=… MODELS=… ORT=… LICENSES=… bash packaging/windows/build-installer.sh       # → dist/*.exe
```

- `OBS_HDR`: cabeceras de OBS (libobs y frontend API) de la versión 32; `IMPLIB`: bibliotecas de importación generadas
  con `dlltool` desde `obs.def` y `obs-frontend-api.def`.
- El instalador lleva FFmpeg, whisper.cpp, los modelos ONNX, ONNX Runtime y las licencias.
- **Pruebas**: lógica pura con pruebas unitarias; el panel con Playwright contra el servidor compilado para Linux
  (datos simulados); el plugin en un **OBS portátil de laboratorio** (nunca el OBS principal). Revisa siempre el
  registro de OBS (`config/obs-studio/logs`) después de probar.
- Versiones: `PLUGIN_VERSION` (plugin), `STUDIO_VERSION` (panel), `ENGINE_VERSION` (motor), `?v=` en `index.html` y
  `VERSION` en `build-installer.sh` se suben juntas.

## 6. Convenciones

- Plugin en **C11** sin Qt (los paneles son web); motor, panel y visión en **C++17**.
- Textos de la interfaz en español, claros y sin jerga. Errores que digan qué hacer.
- Cada archivo empieza con su cabecera `SPDX-License-Identifier` y el copyright de Nathanael Diaz.
- Todo lo que el usuario no pidió va apagado por defecto (limpieza automática, directo vertical…).
- Nada de rutas ni datos personales en el repositorio.

## 7. Licencias

- Todo el proyecto: **Licencia de Uso No Comercial de PRO para OBS Studio 1.0** (`LicenseRef-AIVC-NC-1.0`, archivo
  `LICENSE`): gratis para usar, compartir y mejorar; **prohibido comercializarlo**; las versiones derivadas conservan
  la licencia y el crédito «basado en PRO para OBS Studio, de Nathanael Diaz»; los vídeos de cada usuario son suyos.
- `plugin/`: **GPL-2.0-or-later** (se enlaza con libobs). `shared/`: doble licencia.
- Terceros (FFmpeg GPL-3.0 como programa aparte, whisper.cpp MIT, ONNX Runtime MIT, nlohmann/json MIT, cpp-httplib MIT,
  three.js MIT, stb dominio público/MIT, modelos OpenCV Zoo Apache-2.0, fuentes OFL/Apache): ver `NOTICE.md`.
- Las contribuciones al repositorio original se pueden relicenciar por el autor (`CONTRIBUTING.md`).

## 8. Ideas para el futuro (por orden de valor para los creadores)

1. Director en Vivo también en el lienzo vertical (cambiar escenas verticales según la voz y el juego).
2. Editar fuentes arrastrando directamente en la ventana flotante vertical, no solo en el panel.
3. Clips verticales que reutilicen la composición del lienzo vertical en lugar de recortar el horizontal.
4. Subtítulos en directo en la capa en vivo (whisper en streaming).
5. Traducción de la interfaz a inglés y portugués.
6. Medición continua de rendimiento (CPU/GPU/latencia) visible en el panel.
7. Pruebas automáticas del plugin con un OBS sin interfaz en CI.

## 9. Cómo trabajar en una tarea

1. Lee el código implicado y `docs/changelog.md` antes de cambiar nada; comprueba si la función ya existe.
2. Haz el cambio más pequeño que resuelva el problema de verdad.
3. Compila, prueba en el laboratorio y lee el registro de OBS.
4. Informa con: **IMPLEMENTADO / COMPILADO / PROBADO / PENDIENTE / RENDIMIENTO**, archivos modificados, errores y
   evidencias. Si algo no se pudo probar, dilo claramente.
5. Actualiza `docs/changelog.md` y, si cambia la arquitectura, este documento.
