# Etapa 0 · Compilación del plugin con MSVC + Qt6 (OBS 32.2.2)

Rama `etapa0-msvc`. `main` no se tocó. Ningún archivo existente del proyecto se modificó: solo se añadieron
`msvc/` (CMake, compatibilidad, prueba de Qt, script de bibliotecas de importación), `.github/workflows/etapa0-msvc.yml`
y este documento. PRO Vertical **no** está implementado.

## Resultado (run 49010296821, 2026-12-12)

- **Compilación correcta:** 0 errores, 8 avisos (todos C4996: `obs_properties_add_button` está marcada como obsoleta en
  OBS 32.2.2; ya lo estaba con mingw, que no lo mostraba). Duración del trabajo: 1 min 9 s.
- `ai-viral-clips.dll`: 297.984 bytes, SHA-256 `72B430AA8C875FC333B286CF9B9E1545F701F79EDF7CA2F5380403D3CCF60F55`.
  Exporta las 8 funciones `obs_module_*`. Depende de `obs.dll`, `obs-frontend-api.dll`, `w32-pthreads.dll`,
  DLL de Windows y el CRT de Visual C++ (`VCRUNTIME140.dll` + UCRT), el mismo que usa OBS. **No depende de Qt.**
- Prueba de Qt (`aivc-qt-smoke.dll`, no se instala): compila con moc y enlaza con `Qt6Widgets.dll` y `Qt6Core.dll`.
- **No probado todavía en OBS.** Compilar no es lo mismo que funcionar.

## Dependencias usadas (verificadas)

| Pieza | Versión | Comprobación |
| --- | --- | --- |
| Código de OBS (cabeceras libobs y frontend) | etiqueta `32.2.2` | `git clone --branch 32.2.2` |
| Binarios oficiales de OBS (para `obs.lib`, `obs-frontend-api.lib`, `w32-pthreads.lib`) | `OBS-Studio-32.2.2-Windows-x64.zip` | SHA-256 `4d6e40e3…97e1` (el publicado por OBS) |
| Qt6 | obs-deps `2026-07-15` (`windows-deps-qt6-2026-07-15-x64.zip`), Qt **6.11.1** | SHA-256 igual al de `CMakePresets.json` de OBS 32.2.2 |
| Compilador | Visual Studio 2022, MSVC 14.44.35207, Windows SDK 10.0.26100.0 | runner `windows-2022` de GitHub |

Bibliotecas de importación: 1784 exportaciones de `obs.dll`, 99 de `obs-frontend-api.dll`, 120 de `w32-pthreads.dll`.

## Cambios de compilación respecto a mingw

- Mismos 4 archivos fuente (`aivc-plugin.c`, `aivc-capture.c`, `aivc-dock.c`, `aivc-reaction.c`), C11, `/utf-8`, `/MD`.
- `localtime_r` (3 usos) no existe en MSVC: se resuelve con `msvc/compat/aivc-msvc-compat.h`, inyectado con `/FI`,
  sin tocar el código.
- Hilos: se enlaza con el `w32-pthreads.dll` de OBS en vez del winpthreads estático de mingw.
- Con `/MD`, el plugin y libobs comparten el mismo CRT (evita el tipo de fallo `os_fopen` + `fwrite` visto en 0.12.0).

## Incidencias

- Los artefactos de GitHub Actions se guardan en `*.blob.core.windows.net`, que el proxy del entorno de trabajo
  bloquea: la descarga directa falló. Los registros sí se leen (`gh run view --log`). Ver opciones en el chat.
