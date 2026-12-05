# Registro de cambios
## 2026-11-28 — Fase 0
- Creada la estructura de trabajo y el repositorio local.
- Respaldo de C:\ProgramData\obs-studio-hook con hashes (lab\backups).
- Verificadas versiones de libobs, Qt y plantilla (docs/environment.md).

## 2026-12-05 — v0.1.0 (primera versión funcional, en pruebas)
- Plugin (C, API pública de OBS): búfer propio AI Ring (salida replay_buffer privada, NVENC/AMF/QSV/x264),
  guardar clip con botón y atajo, detección automática por picos de audio, ventana de ajustes en Herramientas,
  lanzamiento del motor al guardar, español e inglés.
- Motor (C++17): análisis de energía, transcripción local con whisper.cpp (descarga del modelo con SHA-1),
  selección del momento con puntuación explicable por categoría, recorte de silencios con salvaguarda,
  subtítulos ASS palabra a palabra, render 9:16 / 1:1 / 16:9 (NVENC → AMF → QSV → x264), miniatura,
  título, descripción, hashtags, biblioteca JSON y galería HTML.
- Pruebas en Linux del motor: clip de 60 s con voz sintética → pico en 42,3 s, momento 22,8–52,8 s, puntuación 73,
  salidas 1080x1920, 1080x1080 y 1920x1080 de 30 s con subtítulos; clip con silencio de 5 s → recortado a 7,95 s.
