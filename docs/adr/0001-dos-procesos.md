# ADR 0001 — Plugin en OBS + motor de IA en proceso independiente
Estado: aceptada (2026-11-28)
Decisión: el plugin (C++/Qt, dentro de OBS) captura, almacena en búfer y muestra la interfaz; el motor de IA es un ejecutable aparte comunicado por IPC.
Motivos: aislar fallos y consumo de la IA del proceso de OBS; separar licencias.
