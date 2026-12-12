/* SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/* PRO para OBS Studio — JARVIS AI: voz y escucha entre el plugin (dentro de OBS) y el Panel del Creador (JARVIS Core).
 *
 * Un único bloque de memoria compartida con dos anillos de audio PCM 16 bits mono a 24 kHz
 * (el formato nativo de la Realtime API de OpenAI y de la voz local de Windows):
 *
 *   salida pública  (Core → plugin): la voz de JARVIS que el plugin entrega a OBS como una fuente de audio real
 *                                    («JARVIS (voz)»), con su volumen, filtros, pistas y monitorización de OBS.
 *   micrófono       (plugin → Core): lo que OBS recibe del micrófono elegido, después de sus filtros
 *                                    (supresión de ruido incluida). Solo se copia mientras el Core lo pide.
 *
 * Los contadores son de muestras y solo crecen; la posición en el anillo es contador % AIVC_VOICE_RING.
 * Ambos procesos abren o crean el bloque (CreateFileMapping devuelve el existente si ya está).
 */
#pragma once
#include <stdint.h>

#define AIVC_SHM_VOICE L"Local\\AIViralClipsJarvisVoice"
#define AIVC_VOICE_MAGIC 0x56434A41u /* "AJCV" */
#define AIVC_VOICE_VERSION 2
#define AIVC_VOICE_RATE 24000
#define AIVC_VOICE_RING (AIVC_VOICE_RATE * 30) /* 30 s por anillo */
#define AIVC_VOICE_CH 6 /* canales de voz pública: 0 = JARVIS, 1..5 = agentes del estudio, cada uno con su fuente en OBS */
#define AIVC_SNAP_W 768 /* fotograma de la salida de OBS para la visión (a petición, nunca continuo) */
#define AIVC_SNAP_H 432

typedef struct aivc_voice_shm {
	uint32_t magic, version;

	/* --- salida pública por canal: escribe el Core, lee el plugin --- */
	volatile uint64_t out_w[AIVC_VOICE_CH];       /* muestras escritas */
	volatile uint64_t out_r[AIVC_VOICE_CH];       /* muestras entregadas a OBS (lo escribe el plugin) */
	volatile uint32_t out_flush[AIVC_VOICE_CH];   /* el Core lo incrementa para descartar lo pendiente (interrupción) */
	volatile uint32_t out_enabled[AIVC_VOICE_CH]; /* el Core: 1 = canal público activo (si no, el plugin descarta) */
	char ch_name[AIVC_VOICE_CH][64];              /* el Core: nombre de la fuente en OBS («JARVIS (voz)», «Yari (voz)»…); vacío = sin fuente */

	/* --- micrófono: escribe el plugin, lee el Core --- */
	volatile uint64_t mic_w;      /* muestras escritas */
	volatile uint32_t mic_enable; /* el Core: 1 = quiero escuchar */
	volatile uint32_t mic_muted;  /* el plugin: 1 = OBS tiene el micrófono silenciado (y no se copia si así se configuró) */

	/* --- estado que publica el plugin --- */
	volatile uint64_t plugin_ns;                     /* latido del plugin (os_gettime_ns) */
	volatile uint32_t voice_source[AIVC_VOICE_CH];  /* 1 = la fuente de ese canal existe en OBS */
	volatile uint32_t voice_channel[AIVC_VOICE_CH]; /* canal global de OBS donde está (0 = ninguno) */
	float mic_db;                                    /* nivel RMS del micrófono que se copia (dBFS) */
	float out_db[AIVC_VOICE_CH];                     /* nivel de la voz entregada a OBS por canal (dBFS) */
	char mic_source[128];                            /* nombre de la fuente que se escucha */
	char voice_name[AIVC_VOICE_CH][64];              /* nombre real de la fuente en OBS */
	uint32_t reserved[32];

	/* --- visión: un fotograma de la salida de programa de OBS cuando el Core lo pide --- */
	volatile uint32_t snap_req;  /* el Core lo incrementa para pedir un fotograma */
	volatile uint32_t snap_done; /* el plugin lo iguala a snap_req cuando el fotograma está escrito */
	uint32_t snap_w, snap_h;     /* tamaño real (RGBA, sin relleno) */
	uint64_t snap_ns;
	uint8_t snap_rgba[AIVC_SNAP_W * AIVC_SNAP_H * 4];

	int16_t out[AIVC_VOICE_CH][AIVC_VOICE_RING];
	int16_t mic[AIVC_VOICE_RING];
} aivc_voice_shm;
