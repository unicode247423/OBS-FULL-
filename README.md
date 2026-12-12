<p align="center"><img src="studio/web/logo.svg" width="96" alt="PRO para OBS Studio"></p>

<h1 align="center">PRO para OBS Studio</h1>

<p align="center">
Clips virales automáticos con IA, producción en vivo y Render PRO dentro de OBS.<br>
Gratis para creadores · Creado por <b>Nathanael Diaz</b> · República Dominicana 🇩🇴
</p>

<p align="center">
<a href="LICENSE"><img alt="Licencia" src="https://img.shields.io/badge/licencia-No%20comercial%201.0-orange"></a>
<a href="plugin/LICENSE"><img alt="Plugin" src="https://img.shields.io/badge/plugin-GPL--2.0--or--later-blue"></a>
<img alt="Windows" src="https://img.shields.io/badge/Windows-10%2F11%2064%20bits-0078d4">
<img alt="OBS" src="https://img.shields.io/badge/OBS-30%20a%2033-302e31">
</p>

---

## Qué hace

**Clips automáticos**
- La IA escucha y mira tu grabación o tu directo, detecta los mejores momentos (risas, peleas, jugadas épicas, consejos…) y crea clips verticales listos para TikTok, Shorts y Reels.
- Subtítulos animados, cortes, zooms, efectos de sonido propios y títulos, sin editar a mano.

**Producción en vivo (mientras grabas o transmites)**
- **Director en Vivo**: cambia de plano solo según tu voz, el audio del juego y tu cara (perfiles videojuegos, podcast, noticias y charla).
- **Intro, transiciones propias y cierre** dentro de la grabación: barrido, zoom, cortina, destello o glitch.
- **Memes y sonidos** desde tus carpetas (`Vídeos\AIViralClips\biblioteca`), con reacciones automáticas.
- **Marco vertical 9:16** en su propia colección de escenas, para TikTok y Shorts.
- **OBS invisible en sus propias capturas**: sin el «efecto espejo» al capturar el monitor.

**Después de grabar**
- **Render PRO**: «¿Quieres renderizar este vídeo?». Analiza el vídeo y ajusta solo lo necesario: voz limpia, volumen estándar de redes (−14 LUFS), luz, color, ruido, nitidez y reescalado; HEVC/H.264 por GPU. El original no se toca.
- **Espacio**: cuánto ocupan tus vídeos, borrado a la Papelera o definitivo, y limpieza automática opcional.

**Extras**: Panel del Creador en el navegador, control con gestos de la mano por cámara y JARVIS AI (Gemini gratis u OpenAI).

## Instalar

1. Descarga `AIViralClips-<versión>-Instalador.exe` de la página de **Releases**.
2. Cierra OBS Studio y ejecuta el instalador.
3. Abre OBS: en **Herramientas → PRO para OBS Studio** se abre el Panel del Creador (`http://127.0.0.1:17860`).

Requisitos: Windows 10/11 de 64 bits, OBS Studio 30 a 33. Se recomienda una GPU NVIDIA, AMD o Intel con codificador de vídeo.

## Compilar desde el código

El proyecto se compila de forma cruzada para Windows con MinGW-w64 (también en Linux):

```bash
OBS_HDR=/ruta/a/obs-studio-headers IMPLIB=/ruta/a/implib bash scripts/build-cross.sh   # → build/win64
TOOLS=... MODELS=... ORT=... LICENSES=... bash packaging/windows/build-installer.sh     # → dist/ (NSIS)
```

| Carpeta | Qué es |
|---|---|
| `plugin/` | Plugin de OBS en C (libobs). Licencia GPL-2.0-or-later. |
| `engine/` | Motor de clips y Render PRO (`aivc-engine.exe`, FFmpeg + whisper.cpp). |
| `studio/` | Panel del Creador (`aivc-studio.exe`, servidor local + web). |
| `vision/` | Visión por cámara: manos, cara y expresiones (`aivc-vision.exe`, ONNX Runtime). |
| `shared/` | Protocolos y lógica compartida (Director en Vivo). |
| `tests/` | Pruebas (`gcc -std=c11 -I shared/live tests/live/test_live.c && ./a.out`). |
| `packaging/` | Instalador de Windows (NSIS). |
| `docs/` | Decisiones de diseño (`docs/adr`) y registro de cambios (`docs/changelog.md`). |

## Licencia

**Gratis para usar, compartir y mejorar. Prohibido comercializarlo.**

- ✅ Usarlo gratis, copiarlo y compartirlo gratis.
- ✅ Mejorarlo y publicar tu versión, con la misma licencia y el crédito «basado en PRO para OBS Studio, de Nathanael Diaz».
- ✅ Monetizar **tus vídeos**: lo que creas con PRO para OBS Studio es tuyo.
- ❌ Venderlo, cobrar por descargarlo o instalarlo, meterlo en productos o servicios de pago.
- ©  Los derechos de autor del original son siempre de Nathanael Diaz, aunque se hagan copias o versiones.

Texto completo: [LICENSE](LICENSE) (Licencia de Uso No Comercial de PRO para OBS Studio 1.0). La carpeta `plugin/` es GPL-2.0-or-later porque OBS lo exige ([plugin/LICENSE](plugin/LICENSE)). Componentes de terceros: [NOTICE.md](NOTICE.md).

Para un uso comercial, escribe al autor: **numero2474@gmail.com**.

## Mensaje del creador

PRO para OBS Studio es gratis y siempre lo será. Lo hice para que los creadores de contenido tengamos herramientas profesionales sin pagarle nada a nadie. Si quieres mejorarlo, ¡hazlo!: cada aporte hace que todos tengamos mejores herramientas gratis.

*PRO para OBS Studio no está afiliado al proyecto OBS Studio; «OBS» y «OBS Studio» son marcas de sus propietarios.*

## Apoya el proyecto

PRO para OBS Studio es gratis. Si te ayuda a crear, puedes invitar al creador a un café:

- 💜 **Donar por PayPal** al correo **numero2474@gmail.com** (en PayPal: Enviar → escribe el correo). No hace falta ningún enlace.

## Para IAs y colaboradores

¿Vas a mejorar el proyecto con una IA (Claude, ChatGPT, Gemini…)? Dale primero [docs/PROMPT-IA.md](docs/PROMPT-IA.md): explica la arquitectura, cómo compilar y probar, y las reglas del proyecto.

## Contribuir

¡Las mejoras son bienvenidas! Lee [CONTRIBUTING.md](CONTRIBUTING.md) antes de enviar un *pull request*.
