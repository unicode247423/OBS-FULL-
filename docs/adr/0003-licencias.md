# ADR 0003 — Licencias
Estado: aceptada (2026-12-11, decisión del autor, Nathanael Diaz)

- **Plugin (`plugin/`): GPL-2.0-or-later.** Se carga dentro de OBS y se enlaza con libobs (GPL-2.0-or-later).
- **Resto del proyecto: Licencia de Uso No Comercial de PRO para OBS Studio 1.0** (`LicenseRef-AIVC-NC-1.0`, ver `LICENSE`).
  Motor, Panel del Creador, Render PRO, visión y JARVIS AI son programas independientes (procesos aparte que se
  comunican por archivos y HTTP local), así que no heredan la GPL del plugin.
  - Uso, copia, estudio, mejora y redistribución gratis; prohibido el uso comercial del Software.
  - Las versiones derivadas mantienen la misma licencia y el crédito al autor original.
  - Las contribuciones al repositorio original se pueden relicenciar por el autor (ver `CONTRIBUTING.md`).
  - Los vídeos que produce cada usuario son suyos y se pueden monetizar.
- **`shared/`: doble licencia** (GPL-2.0-or-later dentro del plugin; LicenseRef-AIVC-NC-1.0 en lo demás).
- Sin dependencias Apache-2.0 ni bibliotecas CUDA dentro de la DLL del plugin.
- FFmpeg (GPL-3.0) se distribuye como programa aparte, con enlace a su código fuente.
- Excluido: Ultralytics YOLO (AGPL-3.0).
- No es una licencia «open source» según la OSI: es «código disponible» (source-available).
