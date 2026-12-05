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

## 0.2.0 — 2026-12-05
- Motor: seguimiento de rostro (libfacedetection, BSD-3), encuadre automático (seguir rostro / cámara+juego / difuso / centro),
  zoom de impacto y empuje lento, sacudida en el pico, transiciones xfade entre cortes, efectos de sonido sintetizados propios,
  texto gancho, estilos de subtítulos, volumen -14 LUFS, varios clips por vídeo importado (--max-clips), re-producción (--rerender).
- Panel del Creador (aivc-studio.exe, 127.0.0.1:17860): biblioteca con vídeos, editor de efectos y corte, texto, importar vídeo,
  cuentas (OAuth oficial con PKCE) y publicación en YouTube, TikTok, Facebook Reels e Instagram Reels (APIs oficiales, WinHTTP,
  tokens cifrados con DPAPI). Se integra en OBS como panel de navegador y desde Herramientas.
- Plugin: inicia/cierra el panel con OBS (Job Object), menú "Panel del Creador", sin obs_output_set_mixers.
- Probado en el PC de desarrollo (OBS 32.2.2 portátil): plugin 0.2 carga, panel arranca, clip guardado → motor 0.2 con análisis de
  rostro y NVENC, re-producción 9:16 + 1:1 desde el panel. Publicación: implementada, NO probada (faltan apps de desarrollador).

## 0.2.1 — 2026-12-05
- Ocultar OBS de la captura de pantalla (WDA_EXCLUDEFROMCAPTURE, activado por defecto): sin efecto espejo.
- Filtro "AI Viral Clips — Encuadre automático de vídeo": detecta por movimiento el reproductor dentro de una captura de
  ventana/pantalla y recorta solo el vídeo (16:9, salida fija 1920x1080, suavizado, bloqueo, modo manual).
- "Añadir vídeo de YouTube": fuente de navegador con el reproductor oficial incrustado (página /player del panel).
- Probado: el plugin carga y oculta OBS (la captura de pantalla ya no ve la ventana de OBS); el reproductor incrustado
  carga un vídeo. Pendiente: probar el filtro de encuadre sobre una ventana real de YouTube.

## 0.2.2 — 2026-12-05
- Captura continua (activada por defecto): cada (búfer − 10 s) guarda el búfer, la IA elige el mejor momento y descarta
  lo que no llega a la puntuación mínima (45). Se guarda solo el tramo útil (source.mp4) y se borra el original de 2 min.
- Detección por audio del escritorio además del micrófono (el vídeo/directo que miras también dispara clips).
- Filtro OBS "AI Viral Clips — Cámara redonda" (círculo, cuadrado redondeado o cuadrado, zoom, encuadre, borde).
- Motor: encuadre "Cámara redonda" para reacciones verticales (vídeo sobre fondo difuso + webcam circular con borde).
- Probado en el PC: con Alofoke de fondo, la captura continua creó sola un clip (113 palabras transcritas, puntuación 90,
  webcam detectada → cámara arriba + vídeo) y borró el original. Cámara redonda del motor probada en laboratorio;
  filtro de cámara redonda en OBS sin probar visualmente.
