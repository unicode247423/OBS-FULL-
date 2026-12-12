# AI Audio Studio v1 — prueba en el OBS portátil de laboratorio (2026-12-12)

Autorizado por el creador: reemplazar el plugin solo en el OBS portátil y ejecutar `aas-probe.exe`.
OBS principal: no se tocó. Sin controladores, certificados ni cambios de dispositivos predeterminados de Windows.

## Archivos
| Archivo | SHA256 | Dónde |
|---|---|---|
| Respaldo v5 (antes instalada) | `ccc09be374a6040a8076364de21a091a6ed8672ec3444033368578a54b839ec2` | `Videos\AIViralClips\ai-audio-studio\respaldo-v5\ai-viral-clips.dll` (verificada tras copiar) |
| AI Audio Studio v1 instalada | `84767e8cefcb7b6604ea5d95b36b28575f16c40a8c550fd965114f43c22cbb12` | `OBS-Portable\obs-plugins\64bit\ai-viral-clips.dll` (verificada tras copiar) |
| Sonda | `f72cfee824685b6c97e64dd0ad9d1e603bb207159b83e55cc7dcd989b7543461` | `ai-audio-studio\v1\aas-probe.exe` |
| Informe de la sonda | — | `ai-audio-studio\v1\informe-aas-probe.txt` |
| Registro de la sesión | — | `OBS-Portable\config\obs-studio\logs\2026-12-12 18-42-14.txt` |

Compilación: run 49035263348, commit 894aa93 (rama `ai-audio-studio`).

## Resultados
| # | Prueba | Resultado |
|---|---|---|
| 1 | Sonda de solo lectura | OK: 5 dispositivos (3 salidas, 2 entradas; predeterminados correctos), 2 apps (Sonidos del sistema, Spotify); enumeración 11,9 ms; medidores 1,24 ms |
| 2 | Carga del módulo | OK: «filtro de canal registrado, motor de audio iniciado, panel creado» |
| 3 | Panel: Resumen | OK: salida/micrófono predeterminados, 3 apps, motor en marcha (13,1 ms / 1,77 ms) |
| 4 | Mezclador por aplicación | OK: Sonidos del sistema, Spotify, OBS Studio; silenciar desde el botón del panel aplicado |
| 5 | JARVIS `app_volume:obs studio=60%` | OK verificado: 60 % (antes 100 %) |
| 6 | JARVIS relativo `=~-10` | OK verificado: 50 % (antes 60 %) |
| 7 | JARVIS `app_mute:obs studio=1` | OK verificado; el mezclador mostró «Silenciado» y 50 % |
| 8 | Quitar silencio desde el panel | OK |
| 9 | Restaurar `=100%` | OK verificado: 100 % (antes 50 %) |
| 10 | App inexistente (`sube discord`) | OK: rechazada sin tocar nada, lista las apps con audio |
| 11 | Filtro en Mic/Aux con voz real | OK: entrada, salida, LUFS (−70,7 / −65,2 / −22,3), puerta y saturación medidas |
| 12 | JARVIS `audio_preset:Mic/Aux=voz` | OK verificado |
| 13 | JARVIS `audio_clip_check` | OK: entrada −56,9 dBFS, salida −53,4 dBFS, 0 avisos |
| 14 | Cierre normal (Archivo → Salir) | OK: «All scene data cleared», 0 fugas de memoria, **sin archivo nuevo en crashes** |

## Hallazgos
* **Mic/Aux del laboratorio apuntaba a un micrófono inexistente** (`80070490`): problema previo de configuración, no del
  plugin. Se eligió «Micrófono (Maonocaster E2)» en Ajustes → Audio del OBS de laboratorio.
* **La puerta del preset «Micrófono de directo» (−42 dB) cortaba la voz**: la entrada llega a unos −50 dB (micrófono
  al 59 % en Windows). Como JARVIS escucha Mic/Aux después de los filtros, también dejaría de oír. Se cambió a «Voz
  clara» (sin puerta). Corrección pendiente: umbral automático a partir del ruido de fondo medido.
* El campo de prueba de JARVIS no borra el texto anterior al hacer clic (hay que seleccionar todo).
* Las órdenes se probaron llamando a la función del plugin desde el panel; la ruta por voz (estudio JARVIS) no.

## Pendiente / sin probar
* Mezclador con música real sonando (no hubo audio de aplicaciones durante la prueba).
* Sesión larga de estabilidad (esta duró unos 6,5 min).
* Cierre con PRO Vertical: un cierre limpio tras tres fallos seguidos es una señal, **no una prueba suficiente**.
* Fases 4, 6, 8 y 9 (cables virtuales, buses y matriz, mezclas por salida, instalador).

## Cambios en el laboratorio
* Plugin v1 instalado (respaldo v5 disponible).
* Mic/Aux → «Micrófono (Maonocaster E2)».
* Filtro «AI Audio Studio» en Mic/Aux con el preset «Voz clara».
