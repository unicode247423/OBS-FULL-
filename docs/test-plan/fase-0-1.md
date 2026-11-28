# Plan de pruebas — fases 0 y 1
Estado de todas las pruebas: **No ejecutada**. Una prueba solo se marca como superada si se ejecutó en el equipo y la evidencia cumple el criterio.

| ID | Objetivo | Criterio |
|---|---|---|
| T0.1 | Plugin vacío carga en OBS 32.2.2 portátil | Log sin errores, visible en Gestor de plugins, panel visible |
| T0.2 | Misma DLL carga en OBS 33.0.x portátil (ruta nueva) | Igual que T0.1, sin marca Legacy |
| T1.1 | AI Ring sin grabar ni transmitir (30 min) | Segmentos continuos; frames perdidos = base |
| T1.2 | Extraer clip de 60 s sin recodificar | Reproducible; desfase A/V ≤ 40 ms |
| T1.3 | Efectos en la UI de OBS (Ajustes, Salir) | Documentado; cierre limpio |
| T2.1 | Audio por fuente (mic, sistema) | Pistas separadas; 0 muestras perdidas |
| T2.2 | Vídeo de análisis reducido | 640x360 a 5–10 fps; coste medido |
| T2.3 | Cámara aislada | Solo la webcam; coste medido |
| T3.1 | Convivencia con grabación | Grabación íntegra; sin frames perdidos extra |
| T3.2 | Convivencia con transmisión (RTMP local o clave de prueba) | Sin frames omitidos extra |
| T3.3 | Convivencia con Replay Buffer | Ambos archivos válidos |
| T3.4 | Carga completa con juego | FPS dentro del margen fijado por el arquitecto |
| T3.5 | Cambios de escena/perfil y cierre | Sin cierres inesperados |
| T3.6 | Huella en el sistema | Hashes de obs-studio-hook y %APPDATA%\obs-studio sin cambios |

Reglas del laboratorio: OBS principal cerrado; nunca escribir en C:\ProgramData\obs-studio\plugins; sin cámara virtual en las copias portátiles; OBS 33 sin Captura de juego.
