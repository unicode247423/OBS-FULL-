# Viral Moments Director

Los gestos dirigen los efectos audiovisuales de los momentos que detecta PRO para OBS Studio. No controlan OBS ni la interfaz.

## Flujo

1. **Detección.** El detector de audio (o el botón «Marcar momento ahora») abre un momento: `aivc_reaction_moment_begin`. Suena `detect.wav` y el panel muestra el aviso con el interés, la cuenta atrás y los efectos.
2. **Dirección.** Mientras el momento está abierto, cada gesto reconocido lanza su efecto o su preset (`reaction_studio.json → vmd.map`). El puño deshace el último. Fuera de un momento, los gestos no hacen nada.
3. **Guardado.** El guardado espera mientras sigues dirigiendo: una ventana mínima (12 s por defecto), el final del último efecto programado más 0,5 s y 2,5 s de margen tras el último gesto, con un máximo de 25 s. Nunca interrumpe la grabación ni la captura.
4. **Registro.** Al guardar el búfer se escribe `clips/director/<momento>.json`:
   - id, origen e interés
   - reacción (sonrisa, sorpresa, intensidad, % con rostro)
   - cámara en el lienzo
   - efectos (gesto, efecto, preset, parámetros, duración, posición de la cámara, composición virtual antes/después)
   - historial
5. **Clip.** El plugin lanza el motor con `--director <archivo>`. El motor:
   - convierte cada tiempo a tiempo del vídeo original
   - amplía el corte para que cubra el momento y los efectos
   - conserva los tramos con efectos aunque el recorte de silencios los quitaría
   - guarda `meta.json → director` y reconstruye los efectos en cada render
   - marca el momento como `procesado` con su clip
6. **Edición.** Desde el panel (`POST /api/clips/<id>/fx`) se puede cambiar el momento, la duración, la intensidad o el efecto, desactivar, quitar, repetir o añadir. El clip se reconstruye desde el vídeo original (`--rerender`), sin volver a grabar. También hay vista previa rápida a media resolución.

## Sincronización (auditoría de la captura)

- El búfer AI Ring (salida `replay_buffer` privada) guarda el programa: la composición de OBS con vídeo, webcam y mezcla de audio. Un archivo guardado termina en el instante en que se pide guardar.
- Todos los tiempos del director se miden con el reloj monótono de OBS y se guardan como **segundos antes de guardar**. El motor calcula `t_original = duración_del_archivo − before_save`, así que no depende de la hora del sistema ni de cuándo arranca el motor.
- La escena en directo no cambia. La grabación queda limpia, los efectos no se «queman» dos veces y se pueden editar después. El panel los previsualiza sobre una maqueta.
- Los efectos que necesitan la cámara (destacar la reacción, ampliar/reducir, pantalla dividida) la recortan del vídeo original con el rectángulo que el plugin conocía en el momento del gesto.

| Señal | De dónde sale | Cómo se sincroniza |
|---|---|---|
| Vídeo original + webcam | Programa en el AI Ring | es el archivo fuente |
| Micrófono / audio del contenido | Mezcla del AI Ring (pistas separadas solo en las reacciones de edición posterior) | mismo archivo |
| Detección del momento | plugin, reloj monótono | `detect_before_save` |
| Gestos y efectos | motor de visión → plugin | `before_save` de cada efecto |

## Búfer independiente de la cámara (diseñado, pendiente)

Hoy la cámara sale del programa (recorte de su rectángulo). Si la cámara está tapada, es pequeña o no está en la escena, los efectos pierden calidad. Diseño que no toca la captura actual:

- Una segunda salida `replay_buffer` privada sobre un `obs_view`/lienzo propio que renderiza solo la fuente de cámara, a su resolución nativa y con la misma duración de búfer.
- Se guarda en la misma llamada que el AI Ring. Los dos archivos terminan en la misma petición, así que comparten la misma referencia de «segundos antes de guardar».
- El motor la recibiría como entrada 1. Los efectos de cámara usarían ese flujo en lugar del recorte. Lo demás no cambia.
- Coste: una codificación NVENC más (ligera a 720p) y la memoria del búfer. Debe ser opcional y estar apagada por defecto.

## Efectos

impact_zoom, reaction_highlight, cam_bigger, cam_smaller, split, freeze (repite el fotograma sin cambiar la duración ni el audio), flash, glitch, slide_h, slide_v, spin, intro, outro.

Cada efecto se dibuja con filtros de FFmpeg sobre la línea temporal editada y lleva su propio sonido (impacto/whoosh).

**Cámara lenta** todavía no está implementada: cambia la duración del clip y, con ella, los subtítulos y el audio. Necesita un paso propio, segmento a segmento.
