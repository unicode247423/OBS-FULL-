# Registro de cambios
## 0.12.1 · Se retira el lienzo vertical aparte; vuelve el marco vertical 9:16 — 2026-12-12
- **Retirado el lienzo vertical simultáneo** de 0.12.0 (`aivc-vcanvas.c`, sección y panel acoplable «Vertical 9:16», ventana flotante, rutas `/api/vcanvas/*`). En pruebas reales seguía dando imagen en negro con varias fuentes y no compensaba el tiempo; decisión del creador.
- **Vuelve el «Marco vertical 9:16»** de 0.11 en Producción en vivo: una colección de escenas vertical aparte («AIVC Vertical») que se usa solo si se quiere.
- El plugin quita solo el panel «Vertical 9:16» de OBS si quedó registrado. Las escenas verticales que se hubieran creado quedan guardadas en la colección de OBS sin usarse; no se borra nada.
- Se conservan de 0.12.0: el nombre «PRO para OBS Studio», Soporte y versión, y la corrección de «Ocultar OBS de la captura».
- Aprendido (para quien lo retome): un lienzo de OBS restaurado desde la colección llega sin vídeo (`obs_canvas_has_video`), su transición necesita `obs_source_inc_showing/inc_active`, y las fuentes colocadas mientras el lienzo no tenía vídeo se guardan con tamaño 0 porque OBS 31+ guarda posiciones relativas al lienzo. Nunca mezclar `os_fopen` (CRT de libobs) con `fwrite/fclose` del CRT del plugin.

## 0.12.0 · PRO para OBS Studio: nuevo nombre, lienzo vertical 9:16 a la vez que el horizontal — 2026-12-12 (en laboratorio)
- **Nuevo nombre visible: «PRO para OBS Studio»** (antes «AI Viral Clips»). Los nombres internos (`ai-viral-clips.dll`, carpeta `AIViralClips`, fuentes «AIVC…») no cambian para no romper instalaciones ni escenas. El instalador quita los accesos con el nombre antiguo.
- **Soporte y versión** en el panel: versión del panel, del plugin y de OBS; mensaje del creador (Nathanael Diaz, República Dominicana); donaciones por PayPal a numero2474@gmail.com con botón para copiar; informe de soporte para copiar; enlaces a GitHub, problemas, licencia y carpeta de registros (solo direcciones fijas).
- **Ventana flotante nativa** con la vista previa vertical (como Aitum Vertical), mantiene 9:16, recuerda su posición.
- `docs/PROMPT-IA.md`: prompt maestro para que cualquier IA aprenda el proyecto y lo mejore.
- Correcciones: el lienzo vertical ya no se desactiva al guardar sus ajustes; se libera en orden al cerrar OBS (sin «Double destroy»).
- **Lienzo vertical propio** (`plugin/src/aivc-vcanvas.c`, API de lienzos de OBS 31.1+): un segundo lienzo 1080×1920 (o 720×1280 / 1440×2560) que funciona a la vez que el horizontal, con sus propias escenas, transición de fundido entre escenas verticales y la capa de efectos (intro, transiciones, memes) encima.
- **Fuentes**: añadir las mismas fuentes del lienzo principal (cámara, juego…) o crear nuevas (abre la ventana de propiedades de OBS); colocar con un clic (llenar, ajustar, cámara arriba ⅓ + juego abajo ⅔, mitades, franja 16:9, esquinas) o arrastrando y cambiando el tamaño en la vista previa del panel, con ajuste a bordes y centro; mostrar/ocultar, bloquear, orden, filtros.
- **Grabación vertical** (MP4 fragmentado, legible aunque OBS se cierre mal) y **directo vertical** (RTMP propio, clave cifrada con DPAPI), sueltos o sincronizados con la grabación/transmisión principal.
- Vista previa ligera en el Panel del Creador (JPEG pequeño ~5 fps, solo mientras el panel está abierto en esa sección).
- Copia de seguridad propia de las escenas verticales por colección; con OBS 30/31.0 el plugin carga igual y avisa de que hace falta 31.1+.
- **Ocultar OBS de la captura**: solo la ventana principal (los proyectores y el lienzo de Aitum Vertical ya no se ven en negro); se eliminó la función duplicada.

## 0.11.0 · Grabación producida, marco vertical limpio, Render PRO y Espacio — 2026-12-11 (en laboratorio)
- **Señales del Director corregidas:** la voz se mide contra el suelo de ruido de la sala (baja rápido, sube a 0,3 dB/s) y no contra la base del detector de clips, que seguía a la propia voz y dejaba el estado siempre en «callado»; histéresis para no cortar entre palabras. El panel muestra los dB del micro y del ruido. Con el Director activo, la visión elige sola la primera cámara si no hay una elegida.
- **Marco vertical 9:16:** la causa del lienzo que no cambiaba era el búfer de clips activo (registro de OBS: «Tried to reset when already active»); ahora se pausa y vuelve con la nueva resolución. El vertical usa su propia colección de escenas «AIVC Vertical», vacía, donde el creador coloca sus elementos (ya no se autocolocan cámara ni juego, sin bordes negros); al volver se restauran el lienzo y la colección horizontal. Detecta Aitum Vertical.
- **Efectos de producción dentro de la grabación** (capa en vivo, funcionan aunque el Director esté apagado): intro animada con título y sonido al empezar a grabar o transmitir; transiciones propias (barrido, zoom, cortina, destello, glitch o automático por plano) con «whoosh» en cada cambio de escena; en los cambios del Director la capa tapa la pantalla y el corte ocurre debajo; «Terminar con despedida» muestra el cierre y luego detiene OBS. Botón para poner la capa encima de todas las escenas. Carpetas nuevas `sonidos\intro` y `sonidos\transiciones`.
- **Render PRO** (`engine/src/master.hpp`, `--master`): solo a petición, para una grabación o un clip, en la carpeta que el creador elige; nunca toca el original ni sobrescribe. Limpieza de voz, sonoridad a −14 LUFS/−1 dBTP en dos pasadas, reducción de ruido de imagen, escalado lanczos hasta 4K, color natural/vivo/cine, nitidez, anti-bandas; HEVC o H.264 con NVENC p7 multipase → AMF → QSV → x265/x264. Prioridad baja para no afectar a OBS. Progreso en el panel.
- **Espacio** (`studio/src/studio_pro.inc.cpp`): uso por tipo (búfer, clips, exportados, grabaciones de OBS, Render PRO) y espacio libre del disco; borrar a la Papelera o definitivamente, todo o por antigüedad, con simulación previa y confirmación; limpieza automática opcional (por días o límite de GB, cada hora, desactivada por defecto). Nunca borra archivos escritos hace menos de 3 minutos; un clip se borra con su carpeta entera.
- **OBS no se graba a sí mismo:** las ventanas de OBS (principal, proyectores, paneles sueltos, diálogos) se marcan con `WDA_EXCLUDEFROMCAPTURE`, así que la captura del monitor no las ve y no hay efecto espejo. Activado por defecto; interruptor en Producción en vivo → Captura de pantalla.
- **Aviso al terminar de grabar:** «¿Quieres renderizar este vídeo?». Sí → Render PRO con el último preajuste en la carpeta elegida y se abre el panel con el progreso; No → nada. Se puede desactivar.
- **Render adaptativo (métodos de CapCut, sin pasarse):** analiza 8 fotogramas (brillo, rango de tonos, saturación) y solo corrige lo necesario: re-iluminar escenas oscuras, niveles automáticos con suavizado temporal, realce de color que protege la piel, ruido de imagen más fuerte solo con poca luz, nitidez CAS sin halos, reescalado mínimo a 1080p; mejora de voz (antisibilancias, presencia, menos «barro») y quitar parpadeo opcional. El panel muestra qué se aplicó.
- **Instalador de producción** `AIViralClips-0.11.0-Instalador.exe` (208 MB).
## 0.10.0 · Producción en vivo: Director en Vivo, memes y sonidos, modo vertical — 2026-12-11 (en laboratorio)
- **Director en Vivo** (`plugin/src/aivc-live.inc.c`, lógica en `shared/live/aivc_live_logic.h`): mientras se graba o se transmite elige el plano (Juego/Contenido, Cámara, Charla, Pausa) según la voz, el audio del juego, la cara y la expresión; transición con corte o fundido según el momento; plano mínimo; se aparta 30 s si el creador cambia de escena a mano; modo ensayo que solo registra; perfiles videojuegos, podcast, noticias y charla; reacciones (zoom y corte a cámara) en los picos de emoción. Independiente de la captura de clips. Pruebas: `tests/live/test_live.c` (26 comprobaciones).
- **Capa en vivo y biblioteca**: `Vídeos\AIViralClips\biblioteca\memes|sonidos\<emoción>`; fuente de navegador «AIVC Capa en vivo» con audio enrutado a OBS; elección sin repetir; sonidos propios sembrados solo en carpetas vacías. Panel: sección «Producción en vivo» con estado, planos, registro, botonera y ajustes.
- **Modo vertical 9:16**: guarda el lienzo horizontal, pasa a 1080×1920, crea las escenas «AIVC Vertical · …» y vuelve a horizontal; solo sin grabar ni transmitir.
- Prompt maestro: documento «Prompt maestro — AI Viral Clips Producción en Vivo».

## 0.9.0 · Clips más largos, más rápidos y con más sonidos; gestos con la cámara real; instalador — 2026-12-11
- **Duración de los clips:** mínimos nuevos por tipo (risas 20 s, pelea 30 s, consejo 18 s, baile 18 s, épico 20 s) con más contexto antes del pico; «pelea» ya no pasa de 90 s. Antes salían clips de 6–17 s y de hasta 4 min (medido en la biblioteca del 8 de diciembre: 28 clips). Nuevos ajustes del plugin: duración mínima (20 s) y máxima (75 s). Quitar silencios ya no puede dejar el clip por debajo del mínimo.
- **Clips antes:** la captura continua revisa cada 90 s (antes cada 270 s) y el motor analiza solo la parte nueva del búfer más 45 s de contexto (`--window`), en vez de los 5 minutos completos.
- **Efectos de sonido:** biblioteca nueva de 27 efectos sintetizados (`engine/src/sfx.hpp`): 8 transiciones, 5 ganchos, 5 impactos, 3 subidas de tensión y acentos por tipo (risas, pelea, épico, baile, consejo). Se eligen sin repetir seguidos y de forma estable por clip; hay sonido en cada corte y un cierre suave. El registro del motor anota qué efectos usa cada clip.
- **Gestos:** la visión de los gestos va solo en la cámara elegida (se quita de otras fuentes, como el vídeo de prueba del laboratorio). Si los gestos están activados y no hay cámara elegida, se usa la primera cámara real.
- **Instalador para Windows** (`packaging/windows`, NSIS): plugin en `C:\ProgramData\obs-studio\plugins\ai-viral-clips` (formato de OBS 33+ y bin\64bit para OBS 30–32); motor, panel, visión, JARVIS AI, FFmpeg, whisper y modelos en `%LOCALAPPDATA%\AIViralClips\engine`; desinstalador que conserva clips y ajustes.

## 0.8.1 · JARVIS AI con Gemini gratis — 2026-12-07 (en laboratorio)
- Nuevo proveedor **Gemini** (nivel gratuito de Google): voz a voz con `gemini-3.1-flash-live-preview` e investigación con `gemini-2.5-flash` + búsqueda de Google (fuentes de `groundingMetadata`).
- Adaptador `studio/src/jarvis_gemini.cpp`: traduce entre los eventos de OpenAI Realtime que usa el núcleo y el protocolo BidiGenerateContent de Gemini Live. Retiene las respuestas que nadie pidió hasta que el núcleo decide (palabra «Jarvis» o mesa abierta), contesta «ignorado» a las herramientas no autorizadas, convierte las herramientas y su salida (`toolResponse`), maneja «pulsar para hablar» con activityStart/activityEnd y asigna voces (cedar→Charon, coral→Aoede, ash→Puck).
- Claves: se pega una `AIza…` (Gemini) o una `sk-…` (OpenAI); se guarda cifrada con DPAPI en su propio archivo y elige el proveedor. Las dos pueden convivir y se cambia en Ajustes.
- Pruebas: `tests/jarvis/test_gemini.cpp` (30 comprobaciones) y sección 4b en `test_core.cpp`. Sin probar todavía contra el servidor real de Google (falta la clave).

## 0.8.0 · JARVIS AI + La Cabina (estudio multiagente) — 2026-12-07 (en laboratorio)

**Implementado y probado en Windows (OBS portátil 32.2.2):**
- Fuente de audio nativa de OBS por presentador («JARVIS (voz)», «Yari (voz)», «Wilo (voz)», canales 10–12), creada después de cargar la colección y liberada al cerrar (0 fugas). Las fuentes nuevas copian la monitorización de JARVIS. Nueva acción `monitor:<fuente>=off|monitor|both`.
- Escena «Estudio JARVIS» con La Cabina 3D (Three.js 0.187, MIT): fuente de navegador, a 30 fps, 1,07 ms por fotograma. Rótulo y LED en el que habla, labios movidos por el nivel real de cada canal y director de cámara automático.
- Turnos: solo habla una voz a la vez (comprobado: JARVIS → Yari a 11,0 s → Wilo a 18,9 s).
- Mesa abierta por escena: al pasar a «Estudio JARVIS» la mesa se activa en 0,26 s y espera al creador; al salir se cierra en 1,05 s y se cierran las sesiones (sin gasto).
- Modo local sin clave: voces SAPI (Raúl/Sabina), órdenes en español («prepara el estudio», «vamos a la cabina», «vuelve al juego», grabar/detener con confirmación).

**Implementado y probado solo con servidor simulado (necesita clave de OpenAI, con coste):** conversación Realtime por presentador, debate y show con moderador, herramienta `investigar` (Responses API + web_search, con fuentes `url_citation` compartidas con toda la mesa) y límite de turnos por pregunta (`studio.turns_per_question`, 4 por defecto). Pruebas: `tests/jarvis/test_core.cpp`, 70 comprobaciones.

## 0.7.0 · JARVIS AI Core — 2026-12-07 (en laboratorio)
- Núcleo fuera del proceso de OBS (aivc-studio): configuración, personalidades, memoria con controles, coste y uso, métricas, Visual Core con 7 estados.
- Canal privado (waveOut) y canal público (memoria compartida `AIVC_SHM_VOICE` v2 → fuente nativa de OBS), con detector de fugas y antieco.
- Visión: captura del programa de OBS (768×432, JPEG por WIC). Clave guardada con DPAPI y nunca mostrada.

## 0.6.0 · Jarvis Hand Control — 2026-12-07 (en laboratorio)

**OBS se controla con movimientos cortos de la mano, por la API nativa de OBS** (`obs_frontend_*`, la misma que usa obs-websocket por dentro): sin red ni contraseña, y funciona aunque el servidor WebSocket esté apagado. Las órdenes se ejecutan en el hilo de la interfaz de OBS. Antes de cada una se lee el estado real; después se valida, se ejecuta, se comprueba y queda en el registro (panel y `%LOCALAPPDATA%\AIViralClips\jarvis.log`).

**Movimientos discretos** («pausa → movimiento corto → parada»), medidos en tamaños de palma para que no dependan de la forma de la mano:
- izquierda, derecha, arriba, abajo
- giro de muñeca en los dos sentidos
- hacia la cámara y hacia atrás

La vuelta de un movimiento no cuenta como otro. Las órdenes solo valen dentro de una zona configurable, y hay patrones combinados (p. ej. arriba+arriba). En 60 s de movimientos de juego simulados hubo 0 falsas alarmas; en 60 s hablando y gesticulando, 1.

**Acciones:**
- grabar: iniciar, detener, pausar y reanudar
- transmitir: iniciar y detener (iniciar se rechaza si el perfil no tiene servidor o clave)
- escena siguiente o anterior, o una escena concreta
- transición siguiente o anterior, o una concreta
- silenciar el micrófono o el audio del escritorio
- mostrar u ocultar fuentes y la cámara
- consultar el estado

Detener la grabación, detener la transmisión e iniciar la transmisión piden confirmación (hacia la cámara confirma, hacia atrás cancela, sin respuesta en 4 s se cancela, si se pierde la mano se cancela). Las escenas se eligen antes de cambiar: la escena propuesta se recorre y se confirma, y si no se confirma no cambia. Si hay una transición en curso, el cambio de escena espera a que termine. Un cambio de escena manual se detecta y nunca se revierte.

**Perfiles separados:** Control de OBS, Director de momentos, Composición y Desactivado. Un movimiento nunca dispara dos sistemas, y con el perfil desactivado no se pide reconocimiento. Modo calibración: se reconoce y se muestra con su latencia, sin ejecutar nada.

**Panel → Jarvis Hand Control:**
- estado de OBS, del motor y de la cámara
- indicador de movimiento → acción, con confirmación pendiente
- escenas y transiciones reales, y dibujo de la mano y la zona
- registro de órdenes
- ajustes: sensibilidad, pausa previa, duración máxima, bloqueo entre órdenes, ventana de combinaciones, zona, teclas y acciones de confirmación
- mapeo, patrones, acción de prueba y simulación de movimientos

Probado en Windows (OBS portátil 32.2.2, colección de pruebas con tres escenas y dos transiciones):
- desde el panel: escenas, escena inexistente, transiciones, micrófono y escritorio, inicio y parada de la grabación real, y transmisión rechazada sin servidor (no se emitió nada)
- con movimientos simulados: selección y confirmación de escena, cancelación y caducidad, giros → transiciones, micrófono, patrón de escritorio, arriba+arriba → grabación, pausa y reanudación reales (calidad de grabación «Pequeña»)
- confirmación de la parada por los cuatro caminos: aceptar, cancelar, mano perdida y caducidad
- calibración, separación de perfiles (Director y Desactivado no tocan OBS) y fuentes visibles u ocultas
- al cerrar OBS se paran las órdenes y al volver todo se reconecta solo

Medido con el vídeo de manos como cámara (16 hilos):
- motor de visión: 15 fps, 4–8 ms por fotograma de manos, 55–88 % de un núcleo (≈4 % del total) y 67 MB
- de la captura del fotograma a la decisión: 33 ms (un ciclo del plugin)
- tarea en la interfaz de OBS: ≤ 80 ms en el peor caso (iniciar la grabación), normalmente unos 3 ms
- a los movimientos que empiezan un patrón se suma la ventana de combinación (0,7 s)

Corregido tras las pruebas:
- cierre de OBS por mezclar el `FILE*` de libobs con el CRT de mingw
- ruta de grabación con barras invertidas en el perfil
- entradas duplicadas en el registro
- falso «OBS no responde» por un desbordamiento al restar marcas de tiempo tomadas en el mismo ciclo, que anulaba órdenes sueltas
- pausa: OBS no pausa si la grabación comparte codificador con la transmisión, y ahora se explica
- guardar un ajuste suelto ya no borra el mapeo ni los patrones (fusión por claves en `jarvis` y `vmd`)

Pendiente: probar los movimientos con la mano real ante la webcam (el vídeo de pruebas solo contiene formas estáticas).

## 0.5.0 · Viral Moments Director — 2026-12-06 (en laboratorio)

**Los gestos dirigen los efectos de los momentos, no OBS.** Cuando el detector encuentra un momento (o pulsas «Marcar momento ahora»), suena el aviso, el panel muestra la alerta con el interés y la cuenta atrás, y mientras sigues reaccionando cada gesto añade un efecto o un preset al clip. Fuera de un momento los gestos no hacen nada. El guardado espera mientras diriges (12 s mínimo, hasta 25 s) y nunca interrumpe la grabación ni la captura.

**Registro y reconstrucción.** Cada momento queda en `clips/director/<id>.json`: id, origen, interés, reacción (sonrisa/sorpresa/intensidad/rostro), cámara, efectos con gesto, parámetros, duración, posición de la cámara y composición antes/después, e historial. Los tiempos se guardan como «segundos antes de guardar el búfer» (reloj monótono), así el motor los sitúa en el vídeo original sin depender de la hora del sistema. El motor amplía el corte para incluir tus efectos, conserva esos tramos aunque recorte silencios y reconstruye los efectos sobre el vídeo original en cada render. La escena en directo no cambia: la grabación queda limpia.

**Efectos:** zoom de impacto, destacar la reacción (cámara a pantalla completa), ampliar/reducir cámara, pantalla dividida, congelar imagen (sin cambiar la duración ni el audio), destello, glitch, transición lateral y vertical, giro, entrada y salida, cada uno con su sonido. **Presets:** «Destacar momento», «Locura» y «Pausa dramática», editables (efectos, orden, inicio, duración, intensidad). El puño deshace el último efecto.

**Panel → Reaction Studio → Viral Moments Director:** activación, alerta (también fuera de la sección), marcar momento, deshacer, vista previa animada, historial de acciones, momentos registrados, asignación de gestos, biblioteca de efectos con duración e intensidad, editor de presets y línea temporal de cada clip para editar, quitar, repetir o añadir efectos con vista previa rápida o «Aplicar y volver a exportar», sin volver a grabar. Diseño en `docs/viral-moments-director.md`.

Probado en Linux (motor real): 9 efectos reconstruidos en un clip de 30 s y comprobados fotograma a fotograma; congelar comprobado numéricamente; re-producción con efectos quitados, movidos, desactivados y añadidos.

Probado en Windows (OBS portátil 32.2.2) con un vídeo de gestos como cámara:
- fuera de un momento, los gestos no mueven nada
- marcar momento abre la ventana de 12 s y guarda el registro
- un pellizco real se registró como zoom de impacto
- los presets se expanden en sus pasos y deshacer funciona
- el motor amplió el corte, marcó el momento como procesado y reconstruyó 7 efectos (comprobados en la vista previa)
- la línea temporal se editó y se volvió a exportar desde el panel
- con la webcam real, un gesto real («juntar los dedos») quedó registrado

Corregido tras las pruebas:
- `freezeframes` bloqueaba el render y se sustituyó por `loop`+`select`
- el recorte de silencios se comía los efectos
- en Windows, volver a exportar con máster fallaba porque el enlace duro no sobrescribía la versión anterior (error previo, también afectaba al editor)
- caché del panel, desbordamiento horizontal y números sin redondear en el indicador del motor

Pendiente:
- búfer independiente solo de la cámara (diseñado en el documento)
- cámara lenta en edición (cambia la duración y necesita un paso propio)
- la línea temporal muestra tiempos del tramo original, no del clip ya recortado

## 0.5.0 — 2026-12-06 (en laboratorio) · AI Reaction Studio + Jarvis Hand Control

**Arquitectura.** Cuarto proceso `aivc-vision.exe` fuera de OBS: modelos MediaPipe de manos (detector de palmas + 21 puntos) y expresiones (MobileFaceNet, 7 emociones) en ONNX, con ONNX Runtime cargado en tiempo de ejecución (CPU por defecto; DirectML opcional para la RTX). Una sola instancia (mutex), prioridad baja, en reposo cuando nadie pide análisis y se cierra solo a los 2 minutos sin uso o si OBS desaparece. El plugin solo copia fotogramas reducidos (≤960×540) a memoria compartida cuando se piden y mueve la cámara; el panel lee el estado y envía órdenes. Se eligió «modelos de MediaPipe sin el framework MediaPipe»: el framework C++ exige Bazel y el de Python un intérprete; los archivos .task oficiales no se pueden descargar desde aquí.

**Control por gestos.** Mano abierta, puño, pulgar arriba/abajo, señalar, dos, tres, cuatro, pellizco, deslizar en cuatro direcciones, separar/juntar dedos, dos manos acercándose/alejándose y secuencias. Suavizado One Euro, zona muerta, tolerancia a pérdidas, estabilidad por fotogramas, espera contra repeticiones, activación previa con la mano abierta (12 s), confirmación con el pulgar para acciones importantes, modo práctica, acciones configurables por gesto. Pellizcar y mover arrastra la cámara; dos manos la redimensionan.

**Director.** Mide sonrisa, sorpresa, voz y movimiento; agranda la cámara en las reacciones, la achica cuando manda el contenido, elige la esquina que menos tapa, mantiene cada decisión un mínimo de tiempo y se pausa 20 s si mueves la cámara a mano. Explica cada decisión en el panel.

**Panel Reaction Studio.** Vista en vivo de la mano, mapa de gestos, diseños (PiP, círculo, rectángulo redondeado, pantalla dividida, destacada…) y guardado de diseños propios, director, fuentes y edición posterior.

**Edición posterior.** Sincroniza la grabación de la cámara con el contenido por el audio, analiza expresiones, compone 9:16 o 16:9 con la cámara animada, subtítulos con estilo distinto para tu voz y para el contenido, y pistas separadas (Mezcla / Mi voz / Contenido). Se puede volver a componer.

Probado en Windows (OBS portátil 32.2.2, RTX 3070, CPU): `aivc-vision` sobrevive al antivirus, arranca desde el plugin, 15 fps, manos ≈4,6 ms y expresiones ≈8 ms por fotograma. Con un vídeo de prueba como cámara: activación, arrastre por pellizco, cambio de diseño con «dos», deslizar, redimensionar con dos manos y caducidad de la activación. Con la webcam real: rostro y sonrisas detectados (alegría hasta 0,91), el director agrandó la cámara solo; gestos reales reconocidos (mano abierta → activación, deslizar arriba, pellizco y arrastre, pulgar arriba, tres, dos, puño). Director con la captura de pantalla como contenido: achica la cámara y la lleva a la esquina menos ocupada. Edición posterior en Windows con h264_nvenc (16 s en ~12 s), exportada con máster enlazado. Con todo apagado el motor de visión no se inicia.

Corregido tras las pruebas: deslizamientos falsos al saltar el seguimiento de una mano a otra (salto máximo y coherencia de dirección); gestos accidentales al soltar un pellizco (0,5 s de calma); «juntar dedos» achicaba la cámara cada vez que ibas a agarrarla (ya no tiene acción por defecto); un solo análisis con pico de ocupación movía la cámara de esquina (ocupación suavizada ≈3 s); FFmpeg 8 ya no admite `-filter_complex_script` (el grafo va en línea); el contenido ya vertical se salía del cuadro; un proyecto de reacción fallido no se podía recomponer; la explicación decía «Sincronizado por el audio» sin audio común.

Pendiente: búfer propio solo de la cámara para que los clips automáticos lleven la reacción sincronizada (hoy la reacción se compone en edición posterior o queda en la escena grabada); DirectML no medido; separación de voces por pistas (micrófono / escritorio), no por IA.

## 0.4.0 — 2026-12-06 (en laboratorio)

**Puntuación v2.** Siete factores explicables (interés, emoción, audio, intensidad, contexto, narrativa, calidad) medidos frente a la propia sesión; los factores sin datos no cuentan. Se acabaron los 0/100 sin motivo, el aviso de voz es el correcto (sin voz / fallo de transcripción / falta el modelo) y los títulos salen del contenido sin repetirse. «Repuntuar biblioteca» guarda `meta.v1.json` antes de cambiar nada.

**Duplicados.** Captura continua y detección por audio comparten un registro de acontecimientos con hora real y un cerrojo entre procesos. El mismo momento no se produce dos veces; solo se guarda una versión con una diferencia real (petición tuya, duración muy distinta o puntuación claramente mejor). Los duplicados se ocultan en la biblioteca, sin borrarse.

**Arrastrar y copiar.** Las tarjetas se arrastran directamente desde el panel (el Explorador recibe una copia del vídeo). «Copiar vídeo» lo deja en el portapapeles para pegarlo con Ctrl+V. Si el arrastre falla, «Arrastrar» abre una ventanita nativa con el archivo original.

**Másteres y espacio.** Cada clip guarda un máster de alta calidad (`Masters/<id>/`). El vídeo exportado es un enlace duro al máster: no ocupa el doble. Hay carpeta configurable, interruptor para no guardar másteres, uso de disco por carpeta, limpieza de másteres con cálculo previo (y aviso cuando no libera espacio), informe de grabaciones del búfer (solo se mueven a `raw\_papelera` si lo pides; nunca se borran) y papelera de clips con restauración. Si borras un vídeo exportado, se recupera desde su máster.

**Vídeos terminados.** Resolución y fps reales, duración, fecha, estado (Duplicado / Versión), acciones rápidas (reproducir, ubicación, copiar, arrastrar, re-exportar), vista de lista y papelera.

**Editor y exportación.** Encuadre manual (horizontal, vertical, zoom), volumen ±12 dB, subtítulos editables línea a línea, vista previa rápida a media resolución que no cambia el clip, y perfiles de exportación configurables (TikTok, Instagram Reels, Facebook Reels, YouTube Shorts, Personalizado) con resolución, fps, bitrate, audio y carpeta propios, exportados desde el máster. Máster con más calidad (cq/crf 17, audio 320 k). Modo de trabajo: automático / manual / solo exportar.

**Publicación automática (preparada, apagada por defecto).** Cola, registro de publicaciones con huella del contenido, protección contra duplicados (también al publicar a mano: pide confirmación), límites por plataforma que no se pueden superar (YouTube 100/día, Instagram 50/24 h, Facebook Reels 30/24 h y 3–90 s, TikTok con confirmación del creador en cada vídeo), espera mínima entre publicaciones y modo simulación. Los clips que ya existían nunca se publican solos.

Probado en el laboratorio Linux (motor y panel reales con un clip real): producción con máster enlazado, vista previa, exportación TikTok/Facebook/YouTube, restaurar desde máster, papelera, informe y papelera de raw, limpieza (simulada), perfiles, cola en simulación, bloqueo por duplicado, cuenta no conectada, confirmación de TikTok, topes de plataforma; interfaz revisada en Chromium (ancho y acoplado) sin errores de consola. Compilado para Windows (plugin, motor, panel, ventana de arrastre), ahora sin símbolos: el antivirus del PC borraba el motor sin despojar (comprobado con cuatro variantes).

Probado en Windows (OBS portátil 32.2.2, laboratorio): plugin, panel y motor 0.4.0 en marcha; arrastrar una tarjeta desde el panel acoplado entrega el vídeo real (CF_HDROP con el nombre del título, sin acceso directo .url); «Copiar vídeo» deja el archivo en el portapapeles (CF_HDROP + Preferred DropEffect); exportación TikTok con h264_nvenc; vista previa rápida en 6 s a 540×960 sin cambiar el clip; repuntuación de la biblioteca real (111 clips: mediana 88 → 74, 4 duplicados agrupados, 1 versión, títulos genéricos renovados, copias meta.v1.json); una noche de captura continua real con el motor 0.4.0 (23 clips, 0 errores, 23 másteres enlazados: 0,70 GB de vídeos ocupan 0,26 GB propios); OBS se cierra con normalidad. Corregido tras las pruebas: títulos de repuesto numerados «(4)» y la caché del panel acoplado tras actualizar.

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

## 0.2.3 / 0.2.4 — 2026-12-05
- Sin cámara duplicada: en "cámara arriba + vídeo" y "cámara redonda" se difumina la webcam original dentro del contenido.
- Calidad: búfer a la resolución del lienzo (vista propia, bitrate según resolución); render NVENC p6/hq CQ 19 con AQ
  espacial; Lanczos + CAS + hqdn3d en cámaras ampliadas; audio AAC 256 kbps; voz mejorada (paso alto, afftdn, compresor).
- 7 estilos de subtítulos con fuentes OFL/Apache incluidas (Montserrat, Luckiest Guy, Bebas Neue, Anton, Poppins...),
  3 estilos de transición, barra de progreso, entrada con golpe de zoom, efecto "riser" antes del pico.
- Títulos cortos: la frase completa más llamativa cerca del pico (3–7 palabras).
- OBS: filtro "Cámara HD" (CAS), botones "Optimizar cámaras" y "Mejorar micrófono" (RNNoise, puerta, compresor, limitador).
- Avisos sonoros: al detectar un momento (plugin) y cuando el clip está listo (motor).
- Filtro "Control por gestos": 4 zonas mágicas en la cámara → zoom, sacudida, destello, súper impacto, guardar clip,
  escena siguiente/anterior.
- Probado en el PC: búfer 1920x1080 a 20 Mbps; clips continuos con títulos cortos y NVENC; re-producción con las
  fuentes nuevas. Sin probar visualmente: filtros Cámara HD, cámara redonda, gestos y botones de optimización.

## 0.3.0 — 2026-12-05
- Motor: detección inteligente por tipos (risas, pelea/escándalo, consejo/frase, baile/música, épico) con señales de
  risa (ritmo 4–7 Hz + "jaja"), música (pulso estable), movimiento de imagen, ritmo de habla, léxico ES/EN y frases.
  Duración variable de 10 s a 4 min según el tipo; hasta 3 clips por ventana; variedad entre tipos.
- Webcam duplicada eliminada de verdad: se localizan los bordes reales de la webcam superpuesta y el contenido se
  recorta en la zona libre (difuminado solo como último recurso). La cámara de arriba encuadra exactamente la webcam.
- Plugin: búfer de 5 min (migración automática), captura continua cada 4,5 min con solape de 30 s, desactiva el
  ahorro de energía de Windows (EcoQoS) para que OBS no se frene minimizado.
- Panel: etiqueta del tipo en cada clip y filtro por tipo.
- No se implementa (decisión): detección de desnudos o encuadre de partes del cuerpo.
- Probado en el PC: arranque con búfer 300 s y EcoQoS desactivado; la primera ventana continua produjo 2 clips
  tipo "pelea" con NVENC. Recorte sin webcam probado con un fragmento real (laboratorio).

## 0.3.1 — 2026-12-05 (archivos, nombres y Panel del Creador)
- Almacenamiento central compartido por plugin, motor y panel (%LOCALAPPDATA%\AIViralClips\storage.json): carpeta raíz
  y carpeta de exportados elegibles en Configuración; aviso de carpeta inexistente, sin permiso de escritura o poco espacio;
  el motor se detiene con aviso si quedan menos de 800 MB.
- El vídeo final se guarda con el título de la IA (Este_momento_no_lo_vi_venir.mp4): sin acentos ni símbolos, máx. 80
  caracteres, nombres reservados de Windows evitados, duplicados como _2, _3 sin sobrescribir, nombre de respaldo
  Clip_fecha_id. Junto al vídeo se escriben <nombre>.json (id, título, descripción, hashtags, tipo, puntuación…) y <nombre>.txt.
- Cambiar el título en el panel renombra el vídeo y sus .json/.txt; la biblioteca reencuentra un vídeo renombrado a mano
  (por id en el .json) y marca como «Vídeo no encontrado» los movidos o borrados.
- «Abrir carpeta» abre la carpeta exacta y selecciona el vídeo (SHOpenFolderAndSelectItems); nuevo «Abrir vídeo»;
  error claro si el archivo ya no está.
- Textos por red social (TikTok, Instagram, Facebook, YouTube) editables sin tocar el título/descripción originales.
- Panel del Creador rediseñado: tema oscuro + naranja, secciones Inicio / Mis clips / Actividad de IA / Publicaciones /
  Cuentas / Configuración, vista compacta para el dock de OBS.
- Corrección: al volver a producir un clip antiguo se usa la carpeta de exportados elegida en Configuración.

### Pruebas obligatorias ejecutadas en Windows (OBS portátil 32.2.2, 05/12/2026)
1. Nombre del clip generado: Este_momento_no_lo_vi_venir.mp4 — superada.
2. Usa el título de la IA — superada.
3. Descripción conservada en el .json y el .txt — superada.
4. «Abrir carpeta» abre clips\Exportados — superada (captura del Explorador).
5. Selecciona el vídeo correcto (_2.mp4, 97,1 MB) — superada.
6. Cambio de título → El_jugador_no_podia_creer_lo_que_acababa_de_suceder.mp4 + sidecars, sin huérfanos — superada.
7. Dos vídeos con el mismo título → Este_momento_no_lo_vi_venir.mp4 y …_2.mp4 — superada.
8. Cambio de carpeta de exportados → el clip nuevo se guardó en Exportados_prueba — superada.
9. Reinicio de OBS → carpeta y rutas conservadas — superada.
10. Vídeo enviado a la Papelera desde el Explorador → «Vídeo no encontrado» y error claro al abrir — superada.
    El reencuentro tras renombrar a mano solo se probó en el laboratorio Linux, no en Windows.

## 0.3.2 — 2026-12-05 (Panel del Creador integrado en OBS)
- Antes: el plugin no creaba ningún panel; «Panel del Creador» abría el navegador externo y el panel que se veía en OBS
  era un «panel de navegador personalizado» añadido a mano, guardado en la zona superior (2064×698 px) sobre la vista previa.
- Ahora el plugin registra el panel «AI Viral Clips» como panel acoplable nativo de OBS (lista ExtraBrowserDocks) en
  obs_module_load, antes de que OBS cree los paneles y restaure su disposición (orden comprobado en el código de OBS 32).
  OBS lo gestiona como cualquier panel propio: mover, redimensionar, desacoplar, reacoplar, cerrar y recordar posición.
- Primera instalación: se coloca a la derecha de la vista previa con ancho cómodo (26 % del ancho, 420–640 px) reescribiendo
  la disposición guardada (formato QMainWindow::saveState de Qt 6, validado contra Qt 6.12 real); el resultado se vuelve a
  leer completo antes de guardarlo y, si algo no cuadra, no se toca nada.
- El panel duplicado añadido a mano (misma dirección 127.0.0.1:17860) se retira para no tener dos.
- Ventana maximizada: OBS restaura los paneles antes de maximizar, con el tamaño «normal», y Qt los encogía en cada
  arranque. Al cerrar OBS se iguala el tamaño normal al maximizado para que los anchos elegidos se conserven.
- Cargador local (data/dock.html) que espera al servidor del panel (proceso aparte) y abre http://127.0.0.1:17860/?dock=1;
  el panel muestra «Reconectando…» si el servidor deja de responder y vuelve solo.
- Herramientas: «Abrir el panel en una ventana grande» y «Restaurar el panel acoplado».
- Enlace OBS ↔ panel: el plugin escribe obs_status.json cada 2 s (búfer, detección, emisión/grabación) y atiende la
  petición «Crear clip ahora» del panel (origen «panel»). Endpoints nuevos: estado «obs» en /api/status y POST /api/capture/save.
- Interfaz: Inicio pensado para el panel (estado En línea / Búfer detenido / OBS cerrado, búfer, clips, últimos clips,
  «Crear clip ahora»), iconos SVG, tres tamaños: estrecho (<520 px, barra de iconos), mediano (520–899 px, menú lateral
  compacto con texto) y ancho; editor apilado por debajo de 1000 px y «Ventana grande» para trabajar cómodo.

### Pruebas en Windows (OBS portátil 32.2.2, 05/12/2026)
- Se acopla solo a la derecha de la vista previa en la primera instalación, sin taparla; el panel superior antiguo desaparece — superada.
- Redimensionar arrastrando el borde (la interfaz pasa a menú lateral y luego a vista ancha) — superada.
- Desacoplar (doble clic en el título) y mover la ventana flotante sobre la vista previa — superada.
- Reacoplar arrastrando a la derecha (OBS muestra la zona azul) — superada. El doble clic en la ventana flotante no reacopla
  (comportamiento de OBS), hay que arrastrarla.
- Reiniciar OBS: misma posición y mismo ancho (≈1000 px elegido a mano) — superada tras la corrección del tamaño normal.
- Un solo «AI Viral Clips» en el menú Paneles — superada.
- «Crear clip ahora» desde el panel → clip guardado por OBS (origen panel), producido y exportado — superada.
- Sin probar aún: OBS sin disposición guardada (instalación limpia: el panel se coloca en el segundo arranque) y OBS 33.
