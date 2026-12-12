/* SPDX-License-Identifier: GPL-2.0-or-later — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/* PRO para OBS Studio — VIRAL MOMENTS DIRECTOR (incluido desde aivc-reaction.c)
 *
 * Cuando el detector encuentra un momento (o lo marcas tú), se abre una ventana en la que los gestos
 * DIRIGEN EFECTOS del clip (no controlan OBS). Nada cambia en la escena en directo: la grabación queda
 * limpia y cada acción se registra con su tiempo, su gesto, sus parámetros y la posición de la cámara.
 * Al guardar el clip se escribe director/<momento>.json y el motor reconstruye los efectos sobre el
 * vídeo original; se pueden editar, quitar o repetir después sin volver a grabar.
 *
 * Tiempos: todo se mide con el reloj monótono de OBS y se guarda como «segundos antes de guardar el
 * búfer». El búfer termina cuando se pide guardar, así que el motor convierte cada efecto a tiempo del
 * vídeo original sin depender de la hora del sistema.
 */

#define VMD_MAX_FX 64
#define VMD_MAX_HIST 48
#define VMD_MAX_PRESETS 16
#define VMD_MAX_STEPS 12
#define VMD_MAX_MAP 24
#define VMD_MAX_FXDEF 20

struct vmd_fxdef {
	char id[32];
	float dur, intensity;
};

struct vmd_step {
	char effect[32];
	float at, dur, intensity;
};

struct vmd_preset {
	char name[48];
	int n;
	struct vmd_step steps[VMD_MAX_STEPS];
};

struct vmd_fx {
	int id;
	char effect[32];
	char preset[48];
	char gesture[24];
	uint64_t ns;  /* cuándo se hizo el gesto */
	float at;     /* desplazamiento dentro del preset */
	float dur, intensity;
	struct rectf cam; /* cámara normalizada en el lienzo */
	char comp_before[48], comp_after[48];
	bool undone;
};

static struct {
	/* configuración */
	bool mode_moments; /* true: los gestos dirigen efectos de los momentos (por defecto) */
	float window, max_window, hold_after_fx;
	char map_key[VMD_MAX_MAP][24], map_target[VMD_MAX_MAP][64];
	int nmap;
	struct vmd_fxdef fxdef[VMD_MAX_FXDEF];
	int nfxdef;
	struct vmd_preset presets[VMD_MAX_PRESETS];
	int npresets;
	/* momento abierto */
	bool open;
	char id[40], trigger[16];
	uint64_t t0, last_fx_ns;
	float level;
	struct rectf cam0;
	float smile_max, surprise_max, intensity_max;
	int face_frames, frames;
	struct vmd_fx fx[VMD_MAX_FX];
	int nfx, next_fx_id;
	char virt[48]; /* composición virtual actual (lo que verá el clip) */
	uint64_t virt_until;
	struct {
		float age;
		char text[96];
	} hist[VMD_MAX_HIST];
	int nhist;
	/* sesión */
	uint32_t total;
	char last_file[260];
	uint32_t fx_head;
	char last_effect[32];
	uint64_t last_effect_ns;
} V;
static pthread_mutex_t vmd_mx = PTHREAD_MUTEX_INITIALIZER; /* guardar (hilo de atajos/UI) frente al tick */

static const struct {
	const char *id, *label;
	float dur;
} VMD_EFFECTS[] = {
	{"impact_zoom", "Zoom de impacto", 0.7f},
	{"reaction_highlight", "Destacar la reacción", 2.5f},
	{"cam_bigger", "Ampliar cámara", 3.0f},
	{"cam_smaller", "Reducir cámara", 3.0f},
	{"split", "Pantalla dividida", 3.0f},
	{"freeze", "Congelar imagen", 1.0f},
	{"flash", "Destello", 0.4f},
	{"glitch", "Glitch", 0.8f},
	{"slide_h", "Transición lateral", 0.45f},
	{"slide_v", "Transición vertical", 0.45f},
	{"spin", "Giro", 0.7f},
	{"intro", "Efecto de entrada", 0.8f},
	{"outro", "Efecto de salida", 1.0f},
};
#define VMD_NEFFECTS (sizeof(VMD_EFFECTS) / sizeof(VMD_EFFECTS[0]))

static const char *vmd_label(const char *id)
{
	for (size_t i = 0; i < VMD_NEFFECTS; i++)
		if (strcmp(VMD_EFFECTS[i].id, id) == 0)
			return VMD_EFFECTS[i].label;
	return id;
}

static bool vmd_known(const char *id)
{
	for (size_t i = 0; i < VMD_NEFFECTS; i++)
		if (strcmp(VMD_EFFECTS[i].id, id) == 0)
			return true;
	return false;
}

static const char *VMD_DEFAULT_MAP[][2] = {
	{"open_palm", "none"},	   {"point", "impact_zoom"},	   {"two", "split"},
	{"three", "preset:Destacar momento"}, {"four", "glitch"}, {"thumbs_up", "reaction_highlight"},
	{"thumbs_down", "freeze"},	   {"fist", "undo"},		   {"pinch", "none"},
	{"swipe_left", "slide_h"},	   {"swipe_right", "slide_h"},	   {"swipe_up", "slide_v"},
	{"swipe_down", "slide_v"},	   {"spread", "cam_bigger"},	   {"squeeze", "cam_smaller"},
	{"hands_apart", "spin"},	   {"hands_closer", "flash"},	   {"sequence", "none"},
};

static void vmd_presets_default(void)
{
	V.npresets = 0;
	struct vmd_preset *p = &V.presets[V.npresets++];
	memset(p, 0, sizeof(*p));
	snprintf(p->name, sizeof(p->name), "Destacar momento");
	struct vmd_step s1[] = {{"impact_zoom", 0.0f, 0.6f, 1.0f},
				{"flash", 0.05f, 0.35f, 1.0f},
				{"reaction_highlight", 0.5f, 2.2f, 1.0f},
				{"slide_h", 2.6f, 0.45f, 0.8f}};
	for (size_t i = 0; i < sizeof(s1) / sizeof(s1[0]); i++)
		p->steps[p->n++] = s1[i];

	p = &V.presets[V.npresets++];
	memset(p, 0, sizeof(*p));
	snprintf(p->name, sizeof(p->name), "Locura");
	struct vmd_step s2[] = {{"glitch", 0.0f, 0.8f, 1.0f}, {"spin", 0.2f, 0.7f, 1.0f}, {"flash", 0.9f, 0.3f, 1.0f},
				{"cam_bigger", 1.0f, 2.5f, 1.0f}};
	for (size_t i = 0; i < sizeof(s2) / sizeof(s2[0]); i++)
		p->steps[p->n++] = s2[i];

	p = &V.presets[V.npresets++];
	memset(p, 0, sizeof(*p));
	snprintf(p->name, sizeof(p->name), "Pausa dramática");
	struct vmd_step s3[] = {{"freeze", 0.0f, 1.2f, 1.0f}, {"impact_zoom", 0.0f, 1.2f, 0.6f}, {"flash", 1.2f, 0.3f, 0.8f}};
	for (size_t i = 0; i < sizeof(s3) / sizeof(s3[0]); i++)
		p->steps[p->n++] = s3[i];
}

static void vmd_config_defaults(void)
{
	V.mode_moments = true;
	V.window = 12.0f;
	V.max_window = 25.0f;
	V.hold_after_fx = 2.5f;
	V.nmap = 0;
	for (size_t i = 0; i < sizeof(VMD_DEFAULT_MAP) / sizeof(VMD_DEFAULT_MAP[0]) && V.nmap < VMD_MAX_MAP; i++) {
		snprintf(V.map_key[V.nmap], sizeof(V.map_key[0]), "%s", VMD_DEFAULT_MAP[i][0]);
		snprintf(V.map_target[V.nmap], sizeof(V.map_target[0]), "%s", VMD_DEFAULT_MAP[i][1]);
		V.nmap++;
	}
	V.nfxdef = 0;
	for (size_t i = 0; i < VMD_NEFFECTS && V.nfxdef < VMD_MAX_FXDEF; i++) {
		snprintf(V.fxdef[V.nfxdef].id, sizeof(V.fxdef[0].id), "%s", VMD_EFFECTS[i].id);
		V.fxdef[V.nfxdef].dur = VMD_EFFECTS[i].dur;
		V.fxdef[V.nfxdef].intensity = 1.0f;
		V.nfxdef++;
	}
	vmd_presets_default();
}

static float clampf_(float v, float a, float b)
{
	return v < a ? a : v > b ? b : v;
}

/* «vmd» dentro de reaction_studio.json */
static void vmd_config_load(obs_data_t *d)
{
	vmd_config_defaults();
	if (!d)
		return;
	obs_data_t *v = obs_data_get_obj(d, "vmd");
	if (!v)
		return;
	const char *mode = obs_data_get_string(v, "mode");
	V.mode_moments = !(mode && strcmp(mode, "control") == 0);
	obs_data_set_default_double(v, "window", 12);
	obs_data_set_default_double(v, "max_window", 25);
	obs_data_set_default_double(v, "hold_after_fx", 2.5);
	V.window = clampf_((float)obs_data_get_double(v, "window"), 4, 30);
	V.max_window = clampf_((float)obs_data_get_double(v, "max_window"), V.window, 45);
	V.hold_after_fx = clampf_((float)obs_data_get_double(v, "hold_after_fx"), 0, 6);
	obs_data_t *m = obs_data_get_obj(v, "map");
	if (m) {
		for (int i = 0; i < V.nmap; i++) {
			const char *t = obs_data_get_string(m, V.map_key[i]);
			if (t && *t)
				snprintf(V.map_target[i], sizeof(V.map_target[0]), "%s", t);
		}
		obs_data_release(m);
	}
	obs_data_t *fx = obs_data_get_obj(v, "fx");
	if (fx) {
		for (int i = 0; i < V.nfxdef; i++) {
			obs_data_t *e = obs_data_get_obj(fx, V.fxdef[i].id);
			if (!e)
				continue;
			if (obs_data_has_user_value(e, "dur"))
				V.fxdef[i].dur = clampf_((float)obs_data_get_double(e, "dur"), 0.1f, 10.0f);
			if (obs_data_has_user_value(e, "intensity"))
				V.fxdef[i].intensity = clampf_((float)obs_data_get_double(e, "intensity"), 0.1f, 2.0f);
			obs_data_release(e);
		}
		obs_data_release(fx);
	}
	obs_data_array_t *ps = obs_data_get_array(v, "presets");
	if (ps && obs_data_array_count(ps)) {
		V.npresets = 0;
		for (size_t i = 0; i < obs_data_array_count(ps) && V.npresets < VMD_MAX_PRESETS; i++) {
			obs_data_t *it = obs_data_array_item(ps, i);
			struct vmd_preset *p = &V.presets[V.npresets];
			memset(p, 0, sizeof(*p));
			snprintf(p->name, sizeof(p->name), "%s", obs_data_get_string(it, "name"));
			obs_data_array_t *st = obs_data_get_array(it, "steps");
			for (size_t k = 0; st && k < obs_data_array_count(st) && p->n < VMD_MAX_STEPS; k++) {
				obs_data_t *s = obs_data_array_item(st, k);
				struct vmd_step *sp = &p->steps[p->n];
				snprintf(sp->effect, sizeof(sp->effect), "%s", obs_data_get_string(s, "effect"));
				obs_data_set_default_double(s, "intensity", 1.0);
				sp->at = clampf_((float)obs_data_get_double(s, "at"), 0, 15);
				sp->dur = clampf_((float)obs_data_get_double(s, "dur"), 0.1f, 10);
				sp->intensity = clampf_((float)obs_data_get_double(s, "intensity"), 0.1f, 2);
				if (vmd_known(sp->effect))
					p->n++;
				obs_data_release(s);
			}
			if (st)
				obs_data_array_release(st);
			if (*p->name && p->n)
				V.npresets++;
			obs_data_release(it);
		}
	}
	if (ps)
		obs_data_array_release(ps);
	obs_data_release(v);
}

static const char *vmd_target(const char *key)
{
	for (int i = 0; i < V.nmap; i++)
		if (strcmp(V.map_key[i], key) == 0)
			return V.map_target[i];
	return "none";
}

static const struct vmd_fxdef *vmd_def(const char *id)
{
	for (int i = 0; i < V.nfxdef; i++)
		if (strcmp(V.fxdef[i].id, id) == 0)
			return &V.fxdef[i];
	return NULL;
}

static void vmd_hist(const char *fmt, const char *a)
{
	if (V.nhist >= VMD_MAX_HIST)
		return;
	V.hist[V.nhist].age = V.t0 ? (float)((now_ns() - V.t0) / 1e9) : 0;
	snprintf(V.hist[V.nhist].text, sizeof(V.hist[0].text), fmt, a);
	V.nhist++;
}

static struct rectf vmd_cam_norm(void)
{
	struct rectf r = {0};
	float W, H;
	canvas_size(&W, &H);
	if (R.have_rect && W > 0 && H > 0) {
		r.x = R.cur.x / W;
		r.y = R.cur.y / H;
		r.w = R.cur.w / W;
		r.h = R.cur.h / H;
	}
	return r;
}

/* composición virtual: lo que verá el clip mientras dura un efecto de cámara */
static const char *vmd_virtual_after(const char *effect)
{
	if (strcmp(effect, "cam_bigger") == 0)
		return "cámara grande";
	if (strcmp(effect, "cam_smaller") == 0)
		return "cámara pequeña";
	if (strcmp(effect, "split") == 0)
		return "pantalla dividida";
	if (strcmp(effect, "reaction_highlight") == 0)
		return "reacción a pantalla completa";
	return NULL;
}

static void vmd_live_push(const struct vmd_fx *f, const char *label)
{
	V.fx_head++;
	if (!R.live)
		return;
	aivc_live_shm *L = R.live;
	unsigned k = V.fx_head % 16;
	L->fx[k].id = V.fx_head;
	L->fx[k].age = (float)((f->ns - V.t0) / 1e9) + f->at;
	snprintf(L->fx[k].effect, sizeof(L->fx[k].effect), "%s", f->effect);
	snprintf(L->fx[k].gesture, sizeof(L->fx[k].gesture), "%s", f->gesture);
	snprintf(L->fx[k].label, sizeof(L->fx[k].label), "%s", label);
	snprintf(L->fx[k].moment_id, sizeof(L->fx[k].moment_id), "%s", V.id);
	L->fx_head = V.fx_head;
}

static void vmd_add(const char *effect, const char *preset, const char *gesture, float at, float dur, float intensity)
{
	if (V.nfx >= VMD_MAX_FX)
		return;
	uint64_t t = now_ns();
	struct vmd_fx *f = &V.fx[V.nfx++];
	memset(f, 0, sizeof(*f));
	f->id = ++V.next_fx_id;
	snprintf(f->effect, sizeof(f->effect), "%s", effect);
	snprintf(f->preset, sizeof(f->preset), "%s", preset ? preset : "");
	snprintf(f->gesture, sizeof(f->gesture), "%s", gesture ? gesture : "panel");
	f->ns = t;
	f->at = at;
	f->dur = dur;
	f->intensity = intensity;
	f->cam = vmd_cam_norm();
	const char *before = (V.virt_until && t + (uint64_t)(at * 1e9) < V.virt_until) ? V.virt : "normal";
	snprintf(f->comp_before, sizeof(f->comp_before), "%s", before);
	const char *after = vmd_virtual_after(effect);
	snprintf(f->comp_after, sizeof(f->comp_after), "%s", after ? after : before);
	if (after) {
		snprintf(V.virt, sizeof(V.virt), "%s", after);
		V.virt_until = t + (uint64_t)((at + dur) * 1e9);
	}
	V.last_fx_ns = t;
	char label[64];
	if (preset && *preset)
		snprintf(label, sizeof(label), "%s · %s", preset, vmd_label(effect));
	else
		snprintf(label, sizeof(label), "%s", vmd_label(effect));
	vmd_live_push(f, label);
}

static void vmd_apply_target(const char *target, const char *gesture)
{
	if (!target || !*target || strcmp(target, "none") == 0)
		return;
	uint64_t t = now_ns();
	if (strcmp(target, "undo") == 0) {
		/* quitar la última acción (todo el preset si lo era) */
		int i = V.nfx - 1;
		while (i >= 0 && V.fx[i].undone)
			i--;
		if (i < 0)
			return;
		uint64_t ns = V.fx[i].ns;
		char pre[48];
		snprintf(pre, sizeof(pre), "%s", V.fx[i].preset);
		int n = 0;
		for (int k = i; k >= 0; k--)
			if (!V.fx[k].undone && V.fx[k].ns == ns && strcmp(V.fx[k].preset, pre) == 0) {
				V.fx[k].undone = true;
				n++;
			}
		vmd_hist("Deshecho: %s", *pre ? pre : vmd_label(V.fx[i].effect));
		note_action("Momento: deshecho %s", *pre ? pre : vmd_label(V.fx[i].effect));
		UNUSED_PARAMETER(n);
		return;
	}
	/* el mismo efecto dos veces seguidas en menos de 0,8 s es un rebote del gesto */
	if (strcmp(V.last_effect, target) == 0 && t - V.last_effect_ns < 800000000ULL)
		return;
	snprintf(V.last_effect, sizeof(V.last_effect), "%s", target);
	V.last_effect_ns = t;
	if (strncmp(target, "preset:", 7) == 0) {
		const char *name = target + 7;
		for (int i = 0; i < V.npresets; i++)
			if (strcmp(V.presets[i].name, name) == 0) {
				for (int k = 0; k < V.presets[i].n; k++) {
					const struct vmd_step *s = &V.presets[i].steps[k];
					vmd_add(s->effect, name, gesture, s->at, s->dur, s->intensity);
				}
				vmd_hist("Preset: %s", name);
				note_action("Momento: %s", name);
				return;
			}
		return;
	}
	if (!vmd_known(target))
		return;
	const struct vmd_fxdef *d = vmd_def(target);
	vmd_add(target, NULL, gesture, 0, d ? d->dur : 1.0f, d ? d->intensity : 1.0f);
	vmd_hist("Efecto: %s", vmd_label(target));
	note_action("Momento: %s", vmd_label(target));
}

static const char *vmd_event_key(const aivc_event_rec *e)
{
	switch (e->type) {
	case AIVC_E_GESTURE:
		return aivc_gesture_id(e->a);
	case AIVC_E_PINCH_START:
		return "pinch";
	case AIVC_E_SWIPE_LEFT:
		return R.invert_x ? "swipe_right" : "swipe_left";
	case AIVC_E_SWIPE_RIGHT:
		return R.invert_x ? "swipe_left" : "swipe_right";
	case AIVC_E_SWIPE_UP:
		return "swipe_up";
	case AIVC_E_SWIPE_DOWN:
		return "swipe_down";
	case AIVC_E_SPREAD:
		return "spread";
	case AIVC_E_SQUEEZE:
		return "squeeze";
	case AIVC_E_HANDS_APART:
		return "hands_apart";
	case AIVC_E_HANDS_CLOSER:
		return "hands_closer";
	case AIVC_E_SEQUENCE:
		return "sequence";
	default:
		return NULL;
	}
}

static void vmd_handle_event(const aivc_event_rec *e)
{
	const char *key = vmd_event_key(e);
	if (!key)
		return;
	if (R.calibration) {
		const char *t = vmd_target(key);
		note_action("Práctica: %s", strncmp(t, "preset:", 7) == 0 ? t + 7 : vmd_label(t));
		return;
	}
	pthread_mutex_lock(&vmd_mx);
	if (V.open) /* fuera de un momento los gestos no hacen nada */
		vmd_apply_target(vmd_target(key), key);
	pthread_mutex_unlock(&vmd_mx);
}

/* reacción mientras el momento está abierto (para el registro) */
static void vmd_sample_state(const aivc_state_shm *st)
{
	if (!V.open || !st)
		return;
	pthread_mutex_lock(&vmd_mx);
	V.frames++;
	if (st->face_present)
		V.face_frames++;
	if (st->smile > V.smile_max)
		V.smile_max = st->smile;
	if (st->surprise > V.surprise_max)
		V.surprise_max = st->surprise;
	if (st->intensity > V.intensity_max)
		V.intensity_max = st->intensity;
	pthread_mutex_unlock(&vmd_mx);
}

/* --- API para aivc-plugin.c ------------------------------------------------ */

bool aivc_reaction_vmd_active(void)
{
	return R.ready && V.mode_moments && R.gestures_on;
}

void aivc_reaction_moment_begin(uint64_t t_ns, float level, const char *trigger)
{
	if (!R.ready || !V.mode_moments)
		return;
	pthread_mutex_lock(&vmd_mx);
	if (V.open) { /* ya hay uno abierto: el clip lo cubrirá */
		pthread_mutex_unlock(&vmd_mx);
		return;
	}
	memset(V.fx, 0, sizeof(V.fx));
	V.nfx = 0;
	V.nhist = 0;
	V.open = true;
	V.t0 = t_ns;
	V.last_fx_ns = 0;
	V.level = clampf_(level, 0, 1);
	V.smile_max = V.surprise_max = V.intensity_max = 0;
	V.face_frames = V.frames = 0;
	V.virt[0] = 0;
	V.virt_until = 0;
	V.last_effect[0] = 0;
	snprintf(V.trigger, sizeof(V.trigger), "%s", trigger ? trigger : "auto");
	time_t tt = time(NULL);
	struct tm lt;
#ifdef _WIN32
	localtime_s(&lt, &tt);
#else
	localtime_r(&tt, &lt);
#endif
	strftime(V.id, sizeof(V.id), "m-%Y%m%d-%H%M%S", &lt);
	V.cam0 = vmd_cam_norm();
	V.total++;
	vmd_hist("Momento detectado (%s)", V.trigger);
	note_action("Momento detectado: %s", R.gestures_on ? "dirige los efectos con gestos" : "registrado");
	blog_r(LOG_INFO, "Viral Moments Director: momento %s abierto (%s, interés %.2f)", V.id, V.trigger, V.level);
	pthread_mutex_unlock(&vmd_mx);
}

/* true mientras conviene esperar antes de guardar el clip (sigues dirigiendo) */
static bool moment_hold_locked(uint64_t now);
bool aivc_reaction_moment_hold(uint64_t now)
{
	pthread_mutex_lock(&vmd_mx);
	bool h = moment_hold_locked(now);
	pthread_mutex_unlock(&vmd_mx);
	return h;
}
static bool moment_hold_locked(uint64_t now)
{
	if (!V.open || !aivc_reaction_vmd_active())
		return false;
	float age = (float)((now - V.t0) / 1e9);
	if (age >= V.max_window)
		return false;
	if (age < V.window)
		return true;
	if (V.last_fx_ns) {
		/* esperar a que termine el último efecto programado (presets) + un respiro */
		float tail = 0;
		for (int i = 0; i < V.nfx; i++) {
			float end = (float)((V.fx[i].ns - V.t0) / 1e9) + V.fx[i].at + V.fx[i].dur;
			if (!V.fx[i].undone && end > tail)
				tail = end;
		}
		if (age < tail + 0.5f)
			return true;
		if ((float)((now - V.last_fx_ns) / 1e9) < V.hold_after_fx)
			return true;
	}
	return false;
}

static void rect_arr(obs_data_t *o, const char *k, struct rectf r)
{
	obs_data_array_t *a = obs_data_array_create();
	float v[4] = {r.x, r.y, r.w, r.h};
	for (int i = 0; i < 4; i++) {
		obs_data_t *n = obs_data_create();
		obs_data_set_double(n, "v", v[i]);
		obs_data_array_push_back(a, n);
		obs_data_release(n);
	}
	obs_data_set_array(o, k, a);
	obs_data_array_release(a);
}

/* Cierra el momento al guardar el búfer: escribe director/<id>.json y devuelve su ruta (o NULL). */
const char *aivc_reaction_moment_close(uint64_t save_ns, const char *clip_dir)
{
	static char path[512];
	pthread_mutex_lock(&vmd_mx);
	if (!V.open) {
		pthread_mutex_unlock(&vmd_mx);
		return NULL;
	}
	V.open = false;
	int live_fx = 0;
	for (int i = 0; i < V.nfx; i++)
		live_fx += !V.fx[i].undone;
	char dir[512];
	snprintf(dir, sizeof(dir), "%s/director", clip_dir);
	os_mkdirs(dir);
	snprintf(path, sizeof(path), "%s/%s.json", dir, V.id);

	float W, H;
	canvas_size(&W, &H);
	obs_data_t *o = obs_data_create();
	obs_data_set_int(o, "version", 1);
	obs_data_set_string(o, "id", V.id);
	obs_data_set_string(o, "trigger", V.trigger);
	obs_data_set_string(o, "status", "guardado");
	obs_data_set_double(o, "level", V.level);
	obs_data_set_double(o, "detect_before_save", (double)(save_ns - V.t0) / 1e9);
	{
		time_t tt = time(NULL);
		struct tm lt;
#ifdef _WIN32
		localtime_s(&lt, &tt);
#else
		localtime_r(&tt, &lt);
#endif
		char buf[32];
		strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &lt);
		obs_data_set_string(o, "saved", buf);
	}
	obs_data_set_int(o, "canvas_w", (int)W);
	obs_data_set_int(o, "canvas_h", (int)H);
	obs_data_set_string(o, "cam_source", R.cam_source);
	rect_arr(o, "cam", V.cam0);
	obs_data_t *re = obs_data_create();
	obs_data_set_double(re, "smile_max", V.smile_max);
	obs_data_set_double(re, "surprise_max", V.surprise_max);
	obs_data_set_double(re, "intensity_max", V.intensity_max);
	obs_data_set_double(re, "face_ratio", V.frames ? (double)V.face_frames / V.frames : 0);
	obs_data_set_bool(re, "analyzed", V.frames > 0);
	obs_data_set_obj(o, "reaction", re);
	obs_data_release(re);

	obs_data_array_t *fa = obs_data_array_create();
	for (int i = 0; i < V.nfx; i++) {
		const struct vmd_fx *f = &V.fx[i];
		if (f->undone)
			continue;
		obs_data_t *e = obs_data_create();
		char id[16];
		snprintf(id, sizeof(id), "fx%d", f->id);
		obs_data_set_string(e, "id", id);
		obs_data_set_string(e, "effect", f->effect);
		obs_data_set_string(e, "label", vmd_label(f->effect));
		obs_data_set_string(e, "preset", f->preset);
		obs_data_set_string(e, "gesture", f->gesture);
		obs_data_set_double(e, "before_save", (double)(save_ns - f->ns) / 1e9 - f->at);
		obs_data_set_double(e, "moment_age", (double)(f->ns - V.t0) / 1e9 + f->at);
		obs_data_set_double(e, "dur", f->dur);
		obs_data_set_double(e, "intensity", f->intensity);
		rect_arr(e, "cam", f->cam);
		obs_data_set_string(e, "comp_before", f->comp_before);
		obs_data_set_string(e, "comp_after", f->comp_after);
		obs_data_array_push_back(fa, e);
		obs_data_release(e);
	}
	obs_data_set_array(o, "fx", fa);
	obs_data_array_release(fa);

	vmd_hist("Clip guardado (%s efectos)", live_fx == 1 ? "1" : live_fx ? "varios" : "sin");
	obs_data_array_t *ha = obs_data_array_create();
	for (int i = 0; i < V.nhist; i++) {
		obs_data_t *h = obs_data_create();
		obs_data_set_double(h, "age", V.hist[i].age);
		obs_data_set_string(h, "what", V.hist[i].text);
		obs_data_array_push_back(ha, h);
		obs_data_release(h);
	}
	obs_data_set_array(o, "history", ha);
	obs_data_array_release(ha);

	bool ok = obs_data_save_json_safe(o, path, "tmp", "bak");
	obs_data_release(o);
	snprintf(V.last_file, sizeof(V.last_file), "%s", path);
	blog_r(LOG_INFO, "Viral Moments Director: momento %s guardado con %d efecto(s) en %s", V.id, live_fx, path);
	note_action("Momento guardado: %s", live_fx ? "el clip llevará tus efectos" : "sin efectos");
	pthread_mutex_unlock(&vmd_mx);
	return ok ? path : NULL;
}

static void vmd_live(aivc_live_shm *L, uint64_t t)
{
	pthread_mutex_lock(&vmd_mx);
	L->vmd_on = aivc_reaction_vmd_active();
	L->moment_open = V.open;
	snprintf(L->moment_id, sizeof(L->moment_id), "%s", V.open ? V.id : "");
	snprintf(L->moment_trigger, sizeof(L->moment_trigger), "%s", V.open ? V.trigger : "");
	L->moment_age = V.open ? (float)((t - V.t0) / 1e9) : 0;
	L->moment_level = V.level;
	L->moment_left = 0;
	if (V.open) {
		float age = L->moment_age;
		float left = V.window - age;
		float tail = 0;
		for (int i = 0; i < V.nfx; i++) {
			float end = (float)((V.fx[i].ns - V.t0) / 1e9) + V.fx[i].at + V.fx[i].dur + 0.5f;
			if (!V.fx[i].undone && end > tail)
				tail = end;
		}
		if (tail - age > left)
			left = tail - age;
		if (age + left > V.max_window)
			left = V.max_window - age;
		L->moment_left = left > 0 ? left : 0;
	}
	int n = 0;
	for (int i = 0; i < V.nfx; i++)
		n += !V.fx[i].undone;
	L->moment_fx = n;
	L->moments_total = V.total;
	snprintf(L->last_moment_file, sizeof(L->last_moment_file), "%s", V.last_file);
	pthread_mutex_unlock(&vmd_mx);
}
