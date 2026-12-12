# Avisos y licencias

**PRO para OBS Studio** — Copyright © 2026 Nathanael Diaz.

| Parte | Licencia |
|---|---|
| Todo el repositorio salvo lo indicado abajo (motor `engine/`, Panel del Creador `studio/`, visión `vision/`, `tools/`, `packaging/`, `scripts/`, `tests/`, `docs/`) | [Licencia de Uso No Comercial de PRO para OBS Studio 1.0](LICENSE) (`LicenseRef-AIVC-NC-1.0`) |
| `plugin/` (se carga dentro de OBS y se enlaza con libobs) | [GPL-2.0-or-later](plugin/LICENSE) |
| `shared/` (cabeceras usadas por el plugin y por el motor) | `GPL-2.0-or-later` dentro del plugin; `LicenseRef-AIVC-NC-1.0` en lo demás |

El plugin, el motor, el panel y la visión son **programas independientes** que se comunican por archivos y HTTP local; ninguno se enlaza con otro.

Los vídeos que produces con PRO para OBS Studio son tuyos y puedes monetizarlos.

## Componentes de terceros

Conservan sus propias licencias; sus textos están junto al código o en `engine\LICENSES` en la instalación.

| Componente | Dónde | Licencia |
|---|---|---|
| OBS Studio / libobs (API del plugin) | se enlaza en tiempo de ejecución | GPL-2.0-or-later |
| FFmpeg (compilación «gpl-shared» de BtbN), se ejecuta como programa aparte | instalador, `engine\tools` | GPL-3.0 — código fuente: https://ffmpeg.org/download.html · https://github.com/BtbN/FFmpeg-Builds |
| whisper.cpp (`whisper-cli`) y modelo ggml-base | instalador | MIT |
| ONNX Runtime con DirectML (Microsoft) | `third_party/onnxruntime`, instalador | MIT (DirectML: licencia de Microsoft, ver ThirdPartyNotices) |
| libfacedetection | `engine/src/facedetect` | BSD-3-Clause (`third_party/LICENSE.libfacedetection.txt`) |
| nlohmann/json | `engine/src/json.hpp` | MIT (`engine/src/json.LICENSE.MIT`) |
| cpp-httplib | `studio/src/httplib.h` | MIT (`studio/src/LICENSE.httplib`) |
| stb_image / stb_image_write | `vision/src/stb_image*.h` | Dominio público o MIT (a elección) |
| three.js 0.187 | `studio/web/three.*.js` | MIT (`studio/web/three-LICENSE.txt`) |
| Modelos de OpenCV Zoo (palm_detection_mediapipe, handpose_estimation_mediapipe, facial_expression_recognition_mobilefacenet) | instalador | Apache-2.0 |
| Fuentes Anton, Archivo Black, Bangers, Bebas Neue, Montserrat, Poppins | `engine/fonts` | SIL OFL 1.1 |
| Fuente Luckiest Guy | `engine/fonts` | Apache-2.0 |

Los efectos de sonido los sintetiza el propio PRO para OBS Studio (`engine/src/sfx.hpp`); no contienen muestras de terceros.

Los servicios opcionales (Google Gemini, OpenAI, YouTube, TikTok…) se usan con las claves y cuentas de cada usuario y bajo sus propios términos.
