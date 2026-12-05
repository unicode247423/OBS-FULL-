# ADR 0004 — Producto para cualquier creador, no para un solo equipo
Estado: aceptada (2026-12-05)

Contexto: el equipo de desarrollo (RTX 3070, Ryzen 7 5700X, 32 GB) es solo uno de muchos. La herramienta se distribuirá a creadores con equipos muy distintos.

Decisiones:
1. Detección automática del hardware al instalar y al arrancar (GPU y fabricante, VRAM, CPU, RAM, driver) y perfiles de rendimiento: Básico (sin GPU dedicada o < 6 GB VRAM), Estándar (6–8 GB), Avanzado (≥ 12 GB).
2. Backends de IA intercambiables: CUDA (NVIDIA), Vulkan / Windows ML (AMD, Intel) y CPU. Ninguna función esencial puede exigir NVIDIA.
3. Codificador del búfer según lo disponible: NVENC, AMF, QSV o x264 como respaldo.
4. Procesamiento en la nube opcional (con permiso del usuario) para equipos que no puedan hacer el análisis en local.
5. Modelos descargables bajo demanda según el perfil, no incluidos en el instalador.
6. Instalador para OBS 32.x (ruta antigua) y 33.x (ruta nueva) con detección de la versión de OBS.
7. Interfaz en español e inglés desde el inicio; más idiomas después.
8. Telemetría y envío de errores solo con consentimiento explícito.
9. Pruebas de compatibilidad en una matriz de equipos (NVIDIA, AMD, Intel; 8–32 GB RAM) antes de cada versión pública.
10. Categorías de creador (gaming, podcast, entrevistas, educación, deportes, eventos, negocios) como perfiles configurables, no como suposiciones sobre un único usuario.
