# ai-viral-clips (nombre provisional)

Plugin de OBS Studio con IA para detectar momentos y producir clips para redes sociales.
Arquitectura aprobada: plugin C++/Qt dentro de OBS + motor de IA independiente (IPC) + SQLite + local por defecto.

Estado: **Fase 0 (preparación)**. Todavía no hay código del plugin.

- Compatibilidad objetivo: OBS 32.2.2 y 33.x, compilando contra libobs 32.0.x.
- Toolchain del plugin: Visual Studio 2022 (v143) + Windows SDK 10.0.22621 + CMake ≥ 3.28.
- Licencia del plugin: pendiente de revisión legal (propuesta: GPL-2.0-or-later).

Documentación: `docs/` (decisiones en `docs/adr/`, entorno en `docs/environment.md`, plan de pruebas en `docs/test-plan/`).
