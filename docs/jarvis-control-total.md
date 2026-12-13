# JARVIS — control total de OBS, volumen por aplicación y biblioteca de clips (rama ai-audio-studio)

## Arquitectura
* Canal nuevo `AIVC_C_OBS_CTL`: el estudio envía JSON (hasta 1000 bytes) → el plugin lo ejecuta en el hilo de la
  interfaz de OBS (`plugin/ui/obs-ctl.cpp`) y escribe el resultado en `%LOCALAPPDATA%\AIViralClips\obsctl-<n>.json`.
  El canal anterior (acciones de 128 caracteres, resultado de 96) se queda igual.
* Herramientas nuevas del agente (`studio/src/jarvis_ai.cpp`): `obs_control`, `volumen_aplicacion`, `clips_biblioteca`.
* Las operaciones de OBS se ejecutan de una en una; cada cambio se comprueba leyendo de nuevo el estado real.

## obs_control (operaciones)
estado · listar_fuentes · listar_escenas · tipos_fuente · tipos_filtro · propiedades {fuente, filtro?} ·
ajustar {fuente, filtro?, ajustes} (los ajustes tipo objeto, p. ej. la fuente de letra, se fusionan) ·
crear_fuente · crear_escena · eliminar* · renombrar · transformar (busca la fuente en todas las escenas si no se indica) ·
elemento (visible, bloqueado, orden) · filtro (crear, activar, desactivar, subir, bajar) ·
audio (volumen_db, silencio, monitorización, pistas, sincronía, balance, mono) · video* · grabacion_ajustes* ·
listar_atajos · atajo (cualquier función de OBS con atajo) · perfil* · coleccion* · captura_pantalla · proyector ·
transicion_duracion · dividir_grabacion · capitulo · abrir_propiedades · abrir_filtros.
\* exigen `confirmado: true` (JARVIS pregunta antes). Nunca se leen ni cambian claves de transmisión ni contraseñas.

## volumen_aplicacion
Volumen y silencio de cualquier aplicación de Windows (Spotify, Discord, juego, navegador…) por la API pública de
sesiones de Windows (como el Mezclador de volumen). No usa la API de Spotify ni controla su reproducción.

## clips_biblioteca
listar · ver_papelera · borrar {ids o títulos} · borrar_ultimos {cantidad} · borrar_todos · borrar_grabaciones (las del
búfer que no usa ningún clip) · restaurar · vaciar_papelera (borrado definitivo, también los másteres de esos clips).
Borrar = mover a la papelera (recuperable). Todo borrado pide confirmación. El panel usa las mismas funciones.

## Pruebas en el OBS de laboratorio (2026-12-12)
| Prueba | Resultado |
|---|---|
| obs_control estado | OK en 105 ms: 1920x1080 → 1280x720, 30 fps, perfil «Sin Título», transición 300 ms |
| volumen_aplicacion Spotify 40 % | OK verificado por Windows en 215 ms («antes 30 %»). **Quedó en 40 %** |
| crear_escena «Prueba JARVIS» | OK |
| crear_fuente en la escena recién creada | 1.ª vez FALLO (llegó antes que crear_escena: orden en paralelo); corregido con ejecución en orden; 2.ª vez OK |
| propiedades «Texto prueba» | OK: 16 ajustes con tipos, valores y opciones |
| ajustar texto + tamaño 96 | OK verificado: «font, text» |
| transformar (sin indicar escena) | v4 FALLO (solo buscaba en la escena activa) → v5 OK: posición 960,540 |
| eliminar escena con confirmación | sin probar (JARVIS no respondió: el modo «show» estaba en pausa) |
| clips_biblioteca | sin probar en vivo (compilado) |

Instalado: plugin `785106d9947eb955a665b026365eb9528881b7789803fdf7e9566b995e15d863` (run 49043131892, commit aa967c3),
estudio `568d237da5e36523d08bc8d8c09d4599dc9a4c0a51eb8dca9d54412095794369` (MinGW, misma receta que scripts/build-cross.sh).
Respaldos: estudio 0.12.1 `51ee4eb5…` en `ai-audio-studio\respaldo-studio-0.12.1\`; plugins v1–v4 y v5 de PRO Vertical.
Cierres de OBS 19:37, 19:42, 20:01 y 20:03: limpios, 0 fugas, sin archivo de fallo.
Restos de la prueba en el laboratorio: escena «Prueba JARVIS» con «Texto prueba».
