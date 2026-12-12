# AI Audio Studio — arquitectura, estado y licencias

Módulo de audio integrado en el mismo plugin `ai-viral-clips.dll` (PRO para OBS Studio). Rama: `ai-audio-studio`,
creada desde `pro-vertical` (commit `ea43411`). `main` y `pro-vertical` no se modifican.

> PRO Vertical **no está en `main`** (comprobado con `git merge-base`): la base es la rama `pro-vertical`.
> Al cerrar OBS sigue habiendo un fallo pendiente (`render_convert_plane`, d3d11) en todas las versiones con PRO
> Vertical (17:37, 18:11 y 18:22 del 2026-12-12). Esta rama incluye un intento más de corrección (ver §7); se
> considera **pendiente de validación** hasta cerrar OBS sin generar un archivo en `crashes`.

## 1. Cómo funcionan los referentes (resumen técnico)

| Producto | Pieza clave | Cómo lo hace |
|---|---|---|
| VB-CABLE | Controlador WDM de audio virtual | Un dispositivo de reproducción («CABLE Input») y uno de captura («CABLE Output») en el mismo controlador; lo que se escribe en el búfer de reproducción se copia al de captura. Kernel, firmado por Microsoft. |
| Voicemeeter | Controlador virtual + aplicación mezcladora | Entradas virtuales (VAIO/AUX) por controlador; el mezclador de modo usuario lee los dispositivos físicos y virtuales, mezcla en buses (A1–A5, B1–B3) y escribe en las salidas. |
| VB-Matrix | Enrutador de modo usuario | Matriz de puntos de cruce entre dispositivos ASIO/WDM/KS; todo el DSP en modo usuario. |
| SteelSeries Sonar | Controlador virtual + aplicación | Varios dispositivos virtuales (Game, Chat, Media, Aux, Mic); cada app se envía al suyo y el motor aplica EQ y mezcla hacia los auriculares y el streaming. |
| Microsoft SYSVAD | Ejemplo de controlador WaveRT | Muestra cómo exponer varios endpoints (miniports de onda y topología, búfer cíclico WaveRT). Es referencia de arquitectura, no un producto distribuible tal cual. |

**Conclusión de arquitectura:** solo los *dispositivos que aparecen en Windows* (cables) necesitan modo kernel.
Todo lo demás —enumerar dispositivos, ver y controlar el audio de cada aplicación, medir, mezclar, ecualizar y
enrutar— se hace en **modo usuario** con APIs oficiales, que es más seguro (un error no tumba Windows) y se puede
actualizar sin reinstalar controladores.

## 2. Componentes y responsabilidades

| Componente | Dónde | Modo | Estado |
|---|---|---|---|
| A. AI Virtual Audio Driver | `driver/` (fase 4) | kernel, WaveRT | **pendiente**: necesita firma de Microsoft y tu autorización para instalar |
| B. AI Audio Engine | `plugin/audio/aas-engine-win.cpp` | usuario | implementado y compilado; sonda de solo lectura incluida |
| C. AI Audio Mixer (por aplicación) | motor + pestaña «Mezclador» | usuario | implementado: volumen, silencio, medidor por app |
| D. AI Equalizer / DSP | `plugin/audio/aas-dsp.cpp` | usuario | implementado y **probado** (29 pruebas automáticas) |
| E. AI Audio Routing / buses / matriz | fase 6 | usuario | **pendiente** (captura por proceso + mezcla a dispositivos) |
| F. AI Device Manager | motor + pestaña «Dispositivos» | usuario | implementado (solo lectura) |
| G. AI Audio Profiles | presets del DSP | usuario | 10 presets; perfiles globales de mezcla pendientes |
| H. Interfaz | `plugin/audio/aas-ui.cpp` | Qt dentro de OBS | panel único «AI Audio Studio» con 6 pestañas |
| I. JARVIS Audio | `aas_jarvis_action` + `jv_run_extra` | usuario | acciones del plugin implementadas; frases de voz en el estudio pendientes |

La interfaz no contiene lógica de audio: lee instantáneas del motor y de los filtros y envía órdenes.

## 3. Lo que hay en esta entrega

* **Motor de Windows** (hilo propio, COM en modo MTA): enumera dispositivos activos de reproducción y captura
  (nombre, predeterminado general/comunicaciones, formato de mezcla, volumen, silencio, nivel) y las sesiones de
  audio de cada aplicación en todas las salidas. Agrupa por ejecutable, nombre legible desde la descripción del
  `.exe`, detecta aplicaciones nuevas cada segundo y lee medidores cada 50 ms. Cambia volumen y silencio por
  aplicación con `ISimpleAudioVolume`, igual que el Mezclador de volumen de Windows.
* **DSP propio**: biquads RBJ en doble precisión (campana, estantes, pasa-altos/bajos, muesca, paso banda), EQ
  paramétrico de 8 bandas (5 en la interfaz), puerta de ruido / expansor con histéresis y retención, compresor
  con rodilla suave y enlace estéreo, limitador de picos con anticipación de 1,5 ms que nunca supera el techo,
  balance de potencia constante, medidores Peak/RMS y sonoridad ITU-R BS.1770-4 / EBU R128 (momentánea, corta,
  integrada con compuertas).
* **Filtro de OBS «AI Audio Studio (canal)»** para cualquier fuente de audio (micrófono, escritorio, juego):
  presets, «Escuchar original» para comparar, cada efecto se activa por separado. No bloquea nunca el hilo de
  audio (`try_lock`). Latencia añadida: 1,5 ms solo si el limitador está activo.
* **Panel único** «AI Audio Studio» en OBS: Resumen, Mezclador, Micrófono y canales, Dispositivos, Cables
  virtuales (estado real, sin simular) y JARVIS (con un campo para probar órdenes).
* **JARVIS**: `app_volume:`, `app_mute:`, `audio_preset:`, `audio_clip_check`. Cada orden comprueba el resultado
  leyendo de nuevo el estado de Windows u OBS antes de dar «hecho».

## 4. Limitaciones reales (no se prometen)

* **Salida por aplicación y dispositivo predeterminado**: Windows no tiene API pública para elegir la salida de otra
  aplicación ni para cambiar el predeterminado (las herramientas que lo hacen usan `IPolicyConfig` /
  `IAudioPolicyConfigFactory`, no documentadas). No se usan. Ese enrutamiento llegará con los cables virtuales:
  la aplicación elige «AI Game Audio» en su propio menú y nuestro motor lo procesa.
* **Captura por aplicación** (para buses y matriz): `ActivateAudioInterfaceAsync` con
  `AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK` (Windows 10 compilación 20348 o posterior / Windows 11). No
  captura audio protegido (DRM) ni aplicaciones que usen modo exclusivo o ASIO.
* **Latencia**: no hay latencia cero. Medida: limitador 1,5 ms; el resto de la cadena procesa dentro del bloque
  de OBS sin añadir retardo.

## 5. Cables virtuales: requisitos de firma (bloqueo que requiere tu decisión)

* Desde Windows 10 1607, Windows **no carga controladores de kernel nuevos que no firme el portal de Microsoft**.
* Firma por atestación: cuenta en el Partner Center (programa de hardware) + **certificado EV de firma de código**
  (DigiCert, Sectigo, GlobalSign, SSL.com, Certum, IdenTrust; ~300 USD/año). Azure Trusted Signing no sirve para
  controladores. Los controladores con atestación no se publican en Windows Update para el público.
* La alternativa de pruebas (modo `testsigning`) exige desactivar Secure Boot: **no se hará**.
* Por eso el controlador se puede escribir y compilar (WDK) en la rama, pero **no puede instalarse ni probarse**
  en tu PC sin: (1) certificado EV y cuenta de Partner Center, y (2) tu autorización expresa para instalarlo.

## 6. Spotify

La política para desarrolladores de Spotify prohíbe controlarlo por voz desde un asistente de terceros, además de
mezclar, retransmitir o analizar su contenido. Por eso: no se usa su API, no hay órdenes de voz para Spotify, no se
graba ni se analiza. Spotify aparece **solo como una aplicación más del mezclador de Windows** (sesión de audio con
volumen y silencio, igual que el Mezclador de volumen del sistema). Si quieres que ni eso se aplique a Spotify por
voz, JARVIS puede excluirlo con una lista negra (pendiente de tu decisión).

## 7. Corrección pendiente de validar: fallo al cerrar con PRO Vertical

OBS cierra así (OBS 32.2.2, `closeWindow`): destruye sus propias vistas previas → `saveAll()` →
`SCRIPTING_SHUTDOWN` → `ClearSceneData()` (aquí ocurría el fallo) → `EXIT`. En esta rama PRO Vertical deja de
dibujar su vista previa y retira y suelta su lienzo en `SCRIPTING_SHUTDOWN`, cuando ya se guardó la colección y
todas las fuentes siguen vivas. Validación: cerrar OBS del laboratorio y comprobar que no aparece un archivo nuevo en
`config/obs-studio/crashes`.

## 8. Licencias y dependencias

* Código propio (GPL-2.0, como el plugin). Fórmulas públicas: RBJ Audio EQ Cookbook, ITU-R BS.1770-4, EBU R128 /
  Tech 3341, Giannoulis-Massberg-Reiss (2012). No se copió código de VB-Audio, SteelSeries ni de proyectos de
  terceros.
* Windows SDK (Core Audio) y Qt 6 (LGPL, la de OBS). Sin dependencias nuevas que redistribuir.
* SYSVAD (MIT) solo como referencia para la fase 4; si se reutiliza código, se conservará su aviso MIT.

## 9. Fases

| Fase | Estado |
|---|---|
| 1 Investigación y arquitectura | hecho (este documento) |
| 2 AI Audio Engine | hecho (dispositivos, sesiones, medidores, órdenes) |
| 3 Mezclador | por aplicación hecho; buses pendientes (dependen de la fase 6) |
| 4 Controlador virtual | pendiente: requiere firma EV y autorización |
| 5 DSP Studio | hecho y probado |
| 6 Enrutamiento y matriz | pendiente: captura por proceso + mezcla a dispositivos |
| 7 JARVIS | acciones del plugin hechas; frases en el estudio pendientes |
| 8 Integración OBS | filtro de canal hecho; mezclas por salida pendientes |
| 9 Instalador | pendiente (depende de la fase 4) |
| 10 Validación | pruebas DSP automáticas; prueba en el laboratorio pendiente |
