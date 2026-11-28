# ADR 0002 — Compilar contra libobs 32.0.x
Estado: aceptada (2026-11-28)
Decisión: un único binario compilado contra las cabeceras de OBS 32.0.x para cargar en OBS 32.x y 33.x.
Motivo: libobs (obs-module.c) rechaza módulos compilados con un libobs más nuevo y acepta los más antiguos (solo compara mayor.menor).
Pendiente de prueba: T0.1 y T0.2.
