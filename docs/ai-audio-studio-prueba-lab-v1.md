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

---

# v2 — voz baja en los clips (2026-12-12, 19:25–19:40)

**Síntoma (creador):** en los clips del motor se oye bien a los agentes, pero su voz se oye muy bajita.

**Medición en un clip real** (`clips\20261212-192108-2_te-parece-bien\source.mp4`, RMS en ventanas de 0,5 s):
agentes −15 a −20 dB; voz del creador («Ok, el poder borrar todo lo clip…», «No, no, no, está bien»,
«Seguimos marcando») −37 a −56 dB: **unos 30 dB por debajo**.

**Causas (comprobadas):**
1. El Maonocaster E2 entrega la voz a unos −50 dBFS (volumen del micrófono en Windows: 59 %).
2. El fader de Mic/Aux del OBS de laboratorio estaba a −10,2 dB; las voces de los agentes, a 0 dB.
3. El motor normaliza la mezcla completa (loudnorm −14 LUFS): sube todo por igual, no corrige el equilibrio.

**Corrección:**
* DSP: «Nivelador automático de voz» (AutoLevel): objetivo −18 dB RMS, subida máx. 36 dB, 4 dB/s de subida y
  8 dB/s de bajada; solo se adapta mientras se habla (detector rápido de 50 ms) y congela la ganancia en pausas.
  Activado en los presets Voz clara, Micrófono, Podcast y Comunicación.
* 5 pruebas nuevas (34 en total, todas correctas en Linux y en Windows/MSVC): voz de −50 dB → −17,0 dB; ganancia
  congelada en silencio; tope 36 dB; un grito de +20 dB sigue destacando +17,6 dB; preset Micrófono −16,3 dB sin
  saturar.
* Panel: aviso automático si el fader de Mic/Aux está 6 dB o más por debajo de las voces de los agentes.
* Primera prueba real: el test encontró y se corrigió que la ganancia subía en la cola de cada frase.

**Instalado en el laboratorio:** v2 `42459fcc52c4f084489bde1507aa5cda2d92568252a395e7ff18dc8fdf7c73f4`
(run 49040236595, commit b0e7c04). v1 y respaldo v5 conservados.
Cambios de configuración del laboratorio: preset «Voz clara» (con nivelador) en Mic/Aux y fader de Mic/Aux a 0 dB.

**Medición en vivo con la voz real:** pico de entrada −41,7 dBFS → salida −9,5 dBFS; LUFS −13,5 / −15,5 / −20,0;
sin saturación.

**Cierres de OBS:** la sesión de prueba v1 (18:42) y la sesión del creador (18:50–19:22, 32 min) cerraron sin
archivo de fallo y con 0 fugas. Con los tres fallos anteriores, sigue sin ser evidencia suficiente para PRO Vertical.

# v3 — el nivelador solo sube voz (2026-12-12, 19:35–19:40)

* Clip real tras instalar v2 (`20261212-193156_como-le-le-conte`): Whisper marca «[Música]»; nivel continuo −20 dB
  sin pausas. El nivelador de v2 subía música que llegaba por el canal del micrófono.
* Comprobado en vivo: con música en «Audio del escritorio» (~−9 dB), Mic/Aux mostraba nivel continuo a la vez → el
  micrófono recoge lo que suena en el Maonocaster (altavoces o retorno/loopback del dispositivo). Las voces de los
  agentes, el escritorio y Mic/Aux están en «Monitorizar y salida» hacia el mismo dispositivo.
* Corrección v3: el nivelador solo se adapta si la señal tiene la dinámica de la voz (valles entre sílabas: picos −
  valles ≥ 12 dB, valle mantenido 400 ms). Prueba nueva: música continua a −45 dB → +1,1 dB (no se sube). 35/35 OK.
* v3 instalada: `5d4fbe8d8a1920bc25089d379450df26f41e728450445df34604149c7b695a87` (run 49040998029, commit c915175).
* Cierre 19:37 (sesión 19:30): «All scene data cleared», 0 fugas, sin archivo de fallo (tercer cierre limpio seguido).
* Pendiente del creador: que la música/agentes no entren por el micrófono (auriculares o desactivar el retorno del
  Maonocaster); con eso el nivelador sube solo la voz. Validar con un clip nuevo.
