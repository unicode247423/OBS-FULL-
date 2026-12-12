/* SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/* PRO para OBS Studio — protocolo de memoria compartida entre el plugin de OBS, el motor de visión
 * (aivc-vision) y el Panel del Creador. C puro: lo incluyen el plugin (C) y los ejecutables (C++).
 *
 *  - FRAME   (plugin → visión): fotograma reducido de la cámara (RGBA) y, aparte, del contenido.
 *  - STATE   (visión → plugin/panel): manos, gestos, rostro, expresión y eventos de gesto.
 *  - CONTROL (panel → plugin): órdenes rápidas (aplicar diseño, activar gestos, recalibrar…).
 *  - LIVE    (plugin → panel): estado del estudio en directo (posición de la cámara, diseño, acción pendiente).
 *
 * Escritura con contador de secuencia: el escritor incrementa seq a impar, escribe y lo deja par;
 * el lector copia y repite si seq cambió o era impar. Sin bloqueos que puedan congelar OBS.
 */
#ifndef AIVC_VISION_H
#define AIVC_VISION_H
#include <stdint.h>

#define AIVC_SHM_FRAME L"Local\\AIViralClipsVisionFrame"
#define AIVC_SHM_STATE L"Local\\AIViralClipsVisionState"
#define AIVC_SHM_CONTROL L"Local\\AIViralClipsStudioControl"
#define AIVC_SHM_LIVE L"Local\\AIViralClipsStudioLive"
#define AIVC_VISION_MUTEX L"Local\\AIViralClipsVisionEngine"

#define AIVC_VISION_MAGIC 0x41495631u /* "AIV1" */
#define AIVC_FRAME_MAX_W 960
#define AIVC_FRAME_MAX_H 540
#define AIVC_CONTENT_MAX_W 480
#define AIVC_CONTENT_MAX_H 270

#pragma pack(push, 8)

typedef struct aivc_frame_shm {
	uint32_t magic, version;
	volatile uint32_t seq;   /* par = estable */
	uint32_t w, h;           /* tamaño real del fotograma de cámara (RGBA, sin relleno) */
	uint64_t ts_ns;          /* os_gettime_ns del plugin */
	uint32_t mirrored;       /* 1 si la imagen ya viene en espejo (como se ve en el directo) */
	uint32_t plugin_pid;     /* el motor se cierra si el plugin desaparece */
	volatile uint32_t stop;  /* el plugin pide al motor que termine */
	volatile uint32_t want;  /* bits AIVC_WANT_*: qué análisis hacen falta ahora */
	volatile uint32_t recalibrate; /* contador: si cambia, el motor reinicia filtros y fondos */
	uint32_t cw, ch;         /* fotograma del contenido (0 = no hay) */
	volatile uint32_t cseq;
	uint64_t cts_ns;
	uint32_t reserved[8];
	uint8_t rgba[AIVC_FRAME_MAX_W * AIVC_FRAME_MAX_H * 4];
	uint8_t content_rgba[AIVC_CONTENT_MAX_W * AIVC_CONTENT_MAX_H * 4];
} aivc_frame_shm;

enum {
	AIVC_WANT_HANDS = 1,
	AIVC_WANT_FACE = 2,
	AIVC_WANT_EXPRESSION = 4,
	AIVC_WANT_CONTENT = 8,
};

/* Gestos estáticos (por mano) */
enum aivc_gesture {
	AIVC_G_NONE = 0,
	AIVC_G_OPEN_PALM,
	AIVC_G_FIST,
	AIVC_G_THUMBS_UP,
	AIVC_G_THUMBS_DOWN,
	AIVC_G_POINT,
	AIVC_G_TWO,      /* índice + corazón (victoria) */
	AIVC_G_THREE,
	AIVC_G_PINCH,    /* pulgar e índice juntos */
	AIVC_G_FOUR,
	AIVC_G_COUNT
};

/* Eventos (gestos estables, movimientos y secuencias) */
enum aivc_event {
	AIVC_E_NONE = 0,
	AIVC_E_GESTURE,       /* gesto estático estable: a = gesto, b = mano */
	AIVC_E_PINCH_START,   /* x,y = punto de agarre (0..1) */
	AIVC_E_PINCH_MOVE,    /* x,y = posición actual; dx,dy = desplazamiento desde el inicio */
	AIVC_E_PINCH_END,
	AIVC_E_SWIPE_LEFT,
	AIVC_E_SWIPE_RIGHT,
	AIVC_E_SWIPE_UP,
	AIVC_E_SWIPE_DOWN,
	AIVC_E_SPREAD,        /* separar los dedos (de pellizco a mano abierta): agrandar */
	AIVC_E_SQUEEZE,       /* juntar los dedos (de mano abierta a pellizco): reducir */
	AIVC_E_HANDS_APART,   /* dos manos que se separan: dx = cambio relativo de distancia */
	AIVC_E_HANDS_CLOSER,
	AIVC_E_SEQUENCE,      /* secuencia configurada reconocida: a = índice de secuencia */
	AIVC_E_HANDS_LOST,
	/* Jarvis Hand Control: movimientos discretos (cualquier forma de mano; pausa → movimiento corto → parada) */
	AIVC_E_MOVE_LEFT,     /* x,y = inicio; dx,dy = desplazamiento (0..1); a = mano */
	AIVC_E_MOVE_RIGHT,
	AIVC_E_MOVE_UP,
	AIVC_E_MOVE_DOWN,
	AIVC_E_ROLL_CW,       /* giro de muñeca en el plano de la imagen; dx = grados */
	AIVC_E_ROLL_CCW,
	AIVC_E_PUSH,          /* mano hacia la cámara (crece); dx = proporción de tamaño */
	AIVC_E_PULL,          /* mano hacia atrás (se encoge) */
	AIVC_E_COUNT
};

typedef struct aivc_hand {
	uint32_t present;
	uint32_t right;      /* 1 = mano derecha (tal como se ve) */
	float score;         /* confianza del modelo de puntos */
	float lm[21][3];     /* puntos normalizados 0..1 (x, y) y z relativo */
	float box[4];        /* x1, y1, x2, y2 normalizados */
	uint32_t gesture;    /* aivc_gesture estable */
	uint32_t raw_gesture;/* gesto del último fotograma */
	float pinch;         /* 0 = separados … 1 = juntos */
	float cx, cy;        /* centro de la palma suavizado */
	uint32_t fingers;    /* bits: pulgar=1, índice=2, corazón=4, anular=8, meñique=16 */
	uint32_t reserved[3];
} aivc_hand;

typedef struct aivc_event_rec {
	uint32_t id;      /* número de evento creciente */
	uint32_t type;    /* aivc_event */
	uint32_t a, b;
	float x, y, dx, dy;
	uint64_t ts_ns;
} aivc_event_rec;

#define AIVC_EVENTS 64
#define AIVC_EXPR 7 /* angry, disgust, fearful, happy, neutral, sad, surprised */

typedef struct aivc_state_shm {
	uint32_t magic, version;
	volatile uint32_t seq;
	uint32_t engine_pid;
	uint64_t frame_ts_ns;    /* fotograma al que corresponde */
	uint64_t updated_ns;     /* reloj monotónico del motor */
	float fps;               /* fotogramas analizados por segundo */
	float ms_hands, ms_face; /* tiempo de inferencia */
	uint32_t provider;       /* 0 = CPU, 1 = DirectML (GPU) */
	uint32_t status;         /* 0 = arrancando, 1 = listo, 2 = sin fotogramas, 3 = error */
	char message[128];
	aivc_hand hands[2];
	uint32_t face_present;
	float face_box[4];
	float face_lm[5][2];
	float expr[AIVC_EXPR];   /* probabilidades suavizadas */
	float smile, surprise, intensity; /* señales derivadas 0..1 */
	float motion;            /* movimiento general en la cámara 0..1 */
	float content_busy[4];   /* importancia de cada esquina del contenido (0..1): TL, TR, BL, BR */
	float content_face[4];   /* rostro del contenido (x1,y1,x2,y2) o todo 0 */
	uint32_t content_valid;
	volatile uint32_t event_head; /* id del último evento escrito */
	aivc_event_rec events[AIVC_EVENTS]; /* anillo: events[id % AIVC_EVENTS] */
	float cpu_pct;           /* CPU del proceso de visión (medido, % de un núcleo) */
	float mem_mb;            /* memoria de trabajo del proceso de visión (medida) */
	uint32_t reserved[14];
} aivc_state_shm;

/* Órdenes del panel al plugin */
enum aivc_cmd {
	AIVC_C_NONE = 0,
	AIVC_C_SET_GESTURES,   /* a = 0/1 */
	AIVC_C_RECALIBRATE,
	AIVC_C_APPLY_LAYOUT,   /* text = JSON del diseño */
	AIVC_C_CAM_VISIBLE,    /* a = 0/1/2 (2 = alternar) */
	AIVC_C_SET_DIRECTOR,   /* a = 0/1 */
	AIVC_C_RELOAD_CONFIG,  /* releer reaction_studio.json (gestos, acciones, diseños) */
	AIVC_C_CONFIRM,        /* a = 1 confirmar, 0 cancelar la acción pendiente */
	AIVC_C_NUDGE,          /* x, y = desplazamiento; dx = factor de tamaño */
	AIVC_C_SET_CALIBRATION,/* a = 1: modo práctica (se reconocen gestos pero no se ejecutan acciones) */
	AIVC_C_SETUP_FEED,     /* text = nombre de la fuente; a = 0 cámara, 1 contenido: añade el filtro de visión */
	AIVC_C_REMOVE_FEED,    /* text = nombre de la fuente */
	AIVC_C_MOMENT,         /* Viral Moments Director: a = 1 marcar un momento ahora (como una detección) */
	AIVC_C_FX,             /* text = efecto o «preset:<nombre>»: lanzarlo en el momento abierto (vista previa / sin gesto) */
	AIVC_C_FX_UNDO,        /* quitar el último efecto del momento abierto */
	AIVC_C_JARVIS_ACTION,  /* Jarvis Hand Control: text = acción (misma cola que un gesto; disparador «panel») */
	AIVC_C_JARVIS_REFRESH, /* volver a leer escenas, transiciones y fuentes de OBS */
	AIVC_C_JARVIS_SIMULATE, /* text = movimiento o gesto (move_left, push, thumbs_up…): entra al coordinador como un evento real */
	AIVC_C_VCANVAS,         /* text = orden del lienzo vertical («vc_…»), se ejecuta en el hilo de la interfaz de OBS */
	AIVC_C_OBS_CTL,         /* JARVIS control total de OBS: text = JSON {"op":…}; a = petición; resultado en obsctl-<a>.json */
};

#define AIVC_CMDS 32
typedef struct aivc_cmd_rec {
	uint32_t id, type, a, b;
	float x, y, dx, dy;
	char text[1024];
} aivc_cmd_rec;

typedef struct aivc_control_shm {
	uint32_t magic, version;
	volatile uint32_t head; /* id de la última orden */
	uint32_t reserved;
	aivc_cmd_rec cmds[AIVC_CMDS];
} aivc_control_shm;

typedef struct aivc_live_shm {
	uint32_t magic, version;
	volatile uint32_t seq;
	uint32_t plugin_pid;
	uint64_t updated_ns;
	uint32_t gestures_on, director_on, calibration, cam_visible;
	uint32_t engine_running, engine_provider;
	float cam_x, cam_y, cam_w, cam_h; /* rectángulo de la cámara en el lienzo, normalizado */
	float canvas_w, canvas_h;
	char cam_source[128];
	char content_source[128];
	char layout[64];
	char last_action[128];   /* última acción ejecutada por un gesto */
	char pending[128];       /* acción que espera confirmación (pulgar arriba) */
	uint64_t pending_until_ns;
	uint64_t last_action_ns;
	char director_reason[128];
	/* Viral Moments Director */
	uint32_t vmd_on;          /* los gestos dirigen efectos de los momentos (no controlan OBS) */
	uint32_t moment_open;     /* 1 = hay un momento detectado esperando efectos */
	char moment_id[40];
	char moment_trigger[16];
	float moment_age;         /* s desde la detección */
	float moment_level;       /* interés 0..1 según el detector */
	float moment_left;        /* s que quedan antes de guardar el clip */
	uint32_t moment_fx;       /* efectos registrados en el momento */
	uint32_t moments_total;   /* momentos de la sesión */
	char last_moment_file[260]; /* último registro guardado (director/<id>.json) */
	volatile uint32_t fx_head; /* id del último efecto registrado */
	struct {
		uint32_t id;
		float age;            /* s desde la detección del momento */
		char effect[32];
		char gesture[24];
		char label[64];
		char moment_id[40];
	} fx[16];                 /* anillo: fx[id % 16] */
	/* Jarvis Hand Control (perfiles y control directo de OBS) */
	uint32_t profile;         /* 0 desactivado · 1 control de OBS · 2 director de momentos · 3 composición (antiguo) */
	uint32_t obs_ok;          /* 1 = OBS responde a las órdenes; 0 = no responde (no se envían comandos) */
	uint64_t obs_state_ns;    /* última lectura del estado real de OBS (reloj del plugin) */
	uint32_t rec_active, rec_paused, stream_active, studio_mode, transitioning;
	uint32_t mic_muted, desktop_muted; /* 2 = no existe */
	char scene[96], transition[64];
	uint32_t select_active;   /* navegación por escenas: candidata pendiente de confirmar */
	char select_scene[96];
	float select_left;
	char pending_confirm[64]; /* acción que espera confirmación */
	float confirm_left;
	char last_move[24];       /* último movimiento reconocido */
	float last_move_age;
	uint32_t practice;        /* calibración: se reconoce pero no se ejecuta */
	volatile uint32_t cmd_head;
	struct {
		uint32_t id;
		float age;            /* s desde que se registró */
		char trigger[24];     /* movimiento, gesto, patrón o «panel» */
		char action[40];
		char target[96];
		char result[96];
		int32_t status;       /* 0 en curso · 1 hecho · -1 fallo · 2 omitido · 3 esperando confirmación · 4 cancelado · 5 práctica */
		float latency_ms;     /* captura del fotograma → orden ejecutada en OBS (medido) */
	} cmd[16];                /* anillo: cmd[id % 16] */
	float mic_db, mic_base_db; /* nivel real del micrófono (detector de audio del plugin) */
	float ui_queue_ms, ui_task_ms, tick_gap_ms; /* medidos (máximo de los últimos 5 s): espera y duración de las tareas en la interfaz de OBS, hueco entre ticks */
	uint32_t reserved[11];
} aivc_live_shm;

#pragma pack(pop)

static inline const char *aivc_gesture_id(uint32_t g)
{
	static const char *ids[] = {"none", "open_palm", "fist", "thumbs_up", "thumbs_down", "point", "two", "three", "pinch", "four"};
	return g < AIVC_G_COUNT ? ids[g] : "none";
}
static inline const char *aivc_event_id(uint32_t e)
{
	static const char *ids[] = {"none",	 "gesture",	 "pinch_start",	  "pinch_move", "pinch_end",
				    "swipe_left", "swipe_right", "swipe_up",	  "swipe_down", "spread",
				    "squeeze",	 "hands_apart", "hands_closer", "sequence",	 "hands_lost",
				    "move_left", "move_right", "move_up",	  "move_down",	 "roll_cw",
				    "roll_ccw",	 "push",	 "pull"};
	return e < AIVC_E_COUNT ? ids[e] : "none";
}
#endif
