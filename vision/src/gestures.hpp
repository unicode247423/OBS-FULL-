/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — reconocimiento de gestos a partir de los 21 puntos de cada mano.
// Gestos estáticos con estabilidad (varios fotogramas seguidos), movimientos (deslizar, agarrar y arrastrar,
// separar/juntar dedos, acercar/alejar dos manos) y secuencias configurables, con suavizado One Euro,
// zonas muertas, tolerancia a pérdidas breves del seguimiento y tiempos de espera contra repeticiones.
#pragma once
#include <cmath>
#include <array>
#include <deque>
#include <string>
#include <vector>
#include "../../shared/protocol/aivc_vision.h"

// --- One Euro (Casiez et al. 2012): suave en reposo, rápido al moverse ---
struct OneEuro {
	float mincut = 1.2f, beta = 6.0f, dcut = 1.0f;
	bool init = false;
	float x = 0, dx = 0;
	static float alpha(float cutoff, float dt) { return 1.f / (1.f + 1.f / (2 * (float)M_PI * cutoff * dt)); }
	float f(float v, float dt)
	{
		if (!init || dt <= 0) {
			init = true;
			x = v;
			dx = 0;
			return v;
		}
		float d = (v - x) / dt;
		dx += alpha(dcut, dt) * (d - dx);
		float cut = mincut + beta * std::fabs(dx);
		x += alpha(cut, dt) * (v - x);
		return x;
	}
};

static inline float dist2(const float *a, const float *b) { return std::hypot(a[0] - b[0], a[1] - b[1]); }
// en 3D (z del modelo, en la misma escala que x): distingue dedos doblados hacia la cámara
static inline float dist3(const float *a, const float *b)
{
	float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

struct Classified {
	uint32_t gesture = AIVC_G_NONE;
	uint32_t fingers = 0;
	float pinch_ratio = 1; // distancia pulgar-índice / tamaño de la palma
	float palm = 0;
};

// Clasificación de un fotograma (puntos en píxeles o normalizados, da igual: todo es relativo a la palma)
static Classified classify(const float lm[21][3], bool pinching_before)
{
	Classified c;
	float palm = dist2(lm[0], lm[9]);
	if (palm < 1e-6f)
		return c;
	c.palm = palm;
	auto straight = [&](int a, int b, int t) { // coseno del ángulo en b entre a→b y b→t (3D)
		float v1[3], v2[3], d = 0, n1 = 0, n2 = 0;
		for (int k = 0; k < 3; k++) {
			v1[k] = lm[b][k] - lm[a][k];
			v2[k] = lm[t][k] - lm[b][k];
			d += v1[k] * v2[k], n1 += v1[k] * v1[k], n2 += v2[k] * v2[k];
		}
		return n1 > 0 && n2 > 0 ? d / std::sqrt(n1 * n2) : 0.f;
	};
	// dedos largos: punta lejos de la muñeca (más que la articulación media) y dedo casi recto
	static const int MCP[4] = {5, 9, 13, 17}, PIP[4] = {6, 10, 14, 18}, DIP[4] = {7, 11, 15, 19}, TIP[4] = {8, 12, 16, 20};
	float palm3 = dist3(lm[0], lm[9]);
	int ext = 0;
	for (int i = 0; i < 4; i++) {
		float dt = dist3(lm[TIP[i]], lm[0]), dp = dist3(lm[PIP[i]], lm[0]);
		// recto en las dos articulaciones (en 3D) y la punta claramente más lejos de la muñeca
		bool e = dt > dp * 1.12f && straight(MCP[i], PIP[i], DIP[i]) > 0.7f && straight(PIP[i], DIP[i], TIP[i]) > 0.6f &&
			 dist3(lm[TIP[i]], lm[MCP[i]]) > palm3 * 0.55f;
		if (e) {
			c.fingers |= 2u << i;
			ext++;
		}
	}
	// pulgar: punta lejos de la base del índice y del meñique, y bastante recto
	float th_out = dist2(lm[4], lm[5]) / palm, th_pinky = dist2(lm[4], lm[17]) / palm;
	// medido en vídeo real: pulgar recogido < 0,1 · extendido 0,37–0,6 (en 2D la perspectiva acorta)
	bool thumb = th_out > 0.3f && th_pinky > 0.6f && dist2(lm[4], lm[9]) > dist2(lm[3], lm[9]) && straight(2, 3, 4) > 0.6f;
	if (thumb)
		c.fingers |= 1u;
	c.pinch_ratio = dist2(lm[4], lm[8]) / palm;
	bool idx = c.fingers & 2, mid = c.fingers & 4, ring = c.fingers & 8, pinky = c.fingers & 16;

	// pellizco (con histéresis): pulgar e índice juntos con el índice apuntando, no un puño
	float pin_on = pinching_before ? 0.38f : 0.25f;
	bool idx_up = dist2(lm[8], lm[0]) > palm * 0.85f;
	if (c.pinch_ratio < pin_on && idx_up) {
		c.gesture = AIVC_G_PINCH;
		return c;
	}
	if (ext == 4)
		c.gesture = thumb ? AIVC_G_OPEN_PALM : AIVC_G_FOUR;
	else if (ext == 0) {
		if (thumb) {
			// pulgar arriba / abajo según hacia dónde apunta respecto a su base (y crece hacia abajo)
			float vy = lm[4][1] - lm[2][1], vx = lm[4][0] - lm[2][0];
			float len = std::hypot(vx, vy);
			if (len > 0 && vy < -0.6f * len)
				c.gesture = AIVC_G_THUMBS_UP;
			else if (len > 0 && vy > 0.6f * len)
				c.gesture = AIVC_G_THUMBS_DOWN;
			else
				c.gesture = AIVC_G_NONE;
		} else
			c.gesture = AIVC_G_FIST;
	} else if (ext == 1 && idx)
		c.gesture = AIVC_G_POINT;
	else if (ext == 2 && idx && mid)
		c.gesture = AIVC_G_TWO;
	else if (ext == 3 && idx && mid && ring)
		c.gesture = AIVC_G_THREE;
	else if (ext == 2 && idx && thumb && !mid && !ring && !pinky)
		c.gesture = AIVC_G_TWO; // pulgar + índice también cuenta como «dos»
	return c;
}

struct GestureConfig {
	int stable_frames = 4;      // fotogramas iguales para aceptar un gesto
	float lost_grace = 0.35f;   // s sin ver la mano antes de darla por perdida
	float repeat_cooldown = 1.2f; // s antes de repetir el mismo gesto
	float swipe_dist = 0.22f;   // fracción del ancho en ≤ swipe_time
	float swipe_time = 0.45f;
	float swipe_cooldown = 0.9f;
	float jump_max = 0.15f;     // salto máximo del centro de la palma entre fotogramas
	float post_pinch_quiet = 0.5f; // s sin acciones de gesto estático tras soltar un agarre
	float pinch_deadzone = 0.012f;
	std::vector<std::vector<uint32_t>> sequences; // secuencias de gestos (≤ 1,6 s entre pasos)
	// Jarvis Hand Control: movimientos discretos
	float aspect = 16.0f / 9.0f;  // ancho/alto del fotograma (las distancias se miden en «palmas»)
	float sensitivity = 1.0f;     // 0,5 (exige movimientos más claros) … 2 (más sensible)
	float move_min = 0.08f, move_max = 0.70f; // duración válida del movimiento (s)
	float pre_still = 0.18f;      // pausa previa obligatoria (s): un movimiento continuo de juego no cuenta
	float move_dist = 1.1f;       // desplazamiento mínimo en palmas
	float roll_deg = 35.0f;       // giro mínimo de muñeca
	float push_ratio = 1.22f;     // cambio de tamaño para delante/atrás
	float straight = 0.70f;       // rectitud mínima de la trayectoria
	float zone[4] = {0, 0, 1, 1}; // zona de control (x0,y0,x1,y1): fuera de ella no hay comandos
	float refractory = 0.45f;     // s entre dos movimientos de la misma mano
	float return_window = 0.6f;   // un movimiento contrario justo después es la vuelta de la mano
};

// Detector de movimientos discretos de una mano: independiente de la forma (usa muñeca y nudillos),
// normalizado al tamaño de la palma (vale a cualquier distancia) y con la regla «pausa → movimiento
// corto → parada», que separa un comando de un movimiento continuo (jugar, gesticular al hablar).
struct MotionTrack {
	struct S {
		float t, x, y, s, ang;
	};
	std::deque<S> hist;
	bool moving = false;
	float still_start = -1, stop_since = -1, refractory_until = 0, unstill_since = -1;
	size_t start_i = 0;
	float pre_still_dur = 0;
	uint32_t last_ev = 0;
	float last_ev_t = -10;
	void reset()
	{
		hist.clear();
		moving = false;
		still_start = stop_since = unstill_since = -1;
	}
};

struct HandTrack {
	bool present = false;
	float last_seen = -1;
	float lm[21][3]; // normalizados y suavizados
	OneEuro f[21][2];
	float score = 0;
	bool right = false;
	uint32_t raw = AIVC_G_NONE, stable = AIVC_G_NONE, cand = AIVC_G_NONE;
	int cand_n = 0;
	uint32_t fingers = 0;
	float pinch = 0;
	bool pinching = false;
	float pinch_x0 = 0, pinch_y0 = 0, pinch_x = 0, pinch_y = 0, pinch_lost = -1;
	float last_emit[AIVC_G_COUNT];
	std::deque<std::array<float, 3>> path; // t, x, y del centro de la palma
	float swipe_until = 0;
	float pinch_end_t = -1;
	uint32_t prev_stable = AIVC_G_NONE;
	float prev_stable_t = 0;
	float cx = 0, cy = 0;
	MotionTrack mt;
	HandTrack() { reset(); }
	void reset()
	{
		present = false;
		raw = stable = cand = AIVC_G_NONE;
		cand_n = 0;
		pinching = false;
		for (auto &e : last_emit)
			e = -100;
		path.clear();
		mt.reset();
		for (auto &a : f)
			for (auto &b : a)
				b.init = false;
	}
};

struct GestureEngine {
	GestureConfig cfg;
	HandTrack h[2];
	std::vector<aivc_event_rec> out; // eventos del último paso
	float last_t = -1;
	float two_dist0 = -1, two_last_emit = -1;
	std::deque<std::pair<float, uint32_t>> seq_hist;
	bool any_present_before = false;
	float all_lost_since = -1;

	void emit(uint32_t type, uint32_t a, uint32_t b, float x = 0, float y = 0, float dx = 0, float dy = 0)
	{
		aivc_event_rec e{};
		e.type = type;
		e.a = a;
		e.b = b;
		e.x = x;
		e.y = y;
		e.dx = dx;
		e.dy = dy;
		out.push_back(e);
	}

	// detections: hasta 2 manos en coordenadas normalizadas; slot = índice de seguimiento estable
	void update(float t, const std::vector<std::pair<int, const float (*)[3]>> &dets, const float *scores, const bool *rights)
	{
		out.clear();
		float dt = last_t < 0 ? 0.033f : std::max(0.001f, t - last_t);
		last_t = t;
		bool seen[2] = {false, false};
		for (size_t k = 0; k < dets.size(); k++) {
			int s = dets[k].first;
			if (s < 0 || s > 1)
				continue;
			seen[s] = true;
			HandTrack &ht = h[s];
			if (!ht.present || t - ht.last_seen > cfg.lost_grace) {
				for (auto &a : ht.f)
					for (auto &b : a)
						b.init = false;
				ht.path.clear();
			}
			ht.present = true;
			ht.last_seen = t;
			ht.score = scores[k];
			ht.right = rights[k];
			for (int i = 0; i < 21; i++) {
				ht.lm[i][0] = ht.f[i][0].f(dets[k].second[i][0], dt);
				ht.lm[i][1] = ht.f[i][1].f(dets[k].second[i][1], dt);
				ht.lm[i][2] = dets[k].second[i][2];
			}
			step_hand(s, t);
		}
		// manos que dejan de verse: margen de gracia antes de soltar un agarre o declarar pérdida
		for (int s = 0; s < 2; s++) {
			HandTrack &ht = h[s];
			if (seen[s] || !ht.present)
				continue;
			if (t - ht.last_seen > cfg.lost_grace) {
				if (ht.pinching)
					emit(AIVC_E_PINCH_END, s, 0, ht.pinch_x, ht.pinch_y, ht.pinch_x - ht.pinch_x0, ht.pinch_y - ht.pinch_y0);
				ht.reset();
			}
		}
		two_hands(t);
		bool any = h[0].present || h[1].present;
		if (!any && any_present_before) {
			if (all_lost_since < 0)
				all_lost_since = t;
			if (t - all_lost_since > 0.8f) {
				emit(AIVC_E_HANDS_LOST, 0, 0);
				any_present_before = false;
				all_lost_since = -1;
			}
		} else if (any) {
			any_present_before = true;
			all_lost_since = -1;
		}
	}

	static float angdiff(float a, float b)
	{
		float d = a - b;
		while (d > 180)
			d -= 360;
		while (d < -180)
			d += 360;
		return d;
	}
	void motion_step(int s, float t)
	{
		HandTrack &ht = h[s];
		MotionTrack &m = ht.mt;
		const float A = cfg.aspect, sens = std::max(0.3f, std::min(3.0f, cfg.sensitivity));
		auto L = ht.lm;
		float psz = 0.5f * (std::hypot((L[9][0] - L[0][0]) * A, L[9][1] - L[0][1]) + std::hypot((L[17][0] - L[5][0]) * A, L[17][1] - L[5][1]));
		if (psz < 1e-4f)
			return;
		float ang = std::atan2(L[9][1] - L[0][1], (L[9][0] - L[0][0]) * A) * 57.29578f;
		MotionTrack::S cur{t, ht.cx, ht.cy, psz, ang};
		if (!m.hist.empty() && std::hypot((cur.x - m.hist.back().x) * A, cur.y - m.hist.back().y) > cfg.jump_max * 1.5f)
			m.reset(); // salto de seguimiento (otra mano / redetección): no es un movimiento
		if (m.hist.empty()) {
			m.hist.push_back(cur);
			m.still_start = t;
			return;
		}
		const MotionTrack::S &pv = m.hist.back();
		float dt = std::max(0.01f, t - pv.t);
		float v = std::hypot((cur.x - pv.x) * A, cur.y - pv.y) / psz / dt;  // palmas/s
		float vs = std::fabs(std::log(cur.s / pv.s)) / dt;                  // cambio de tamaño /s
		float va = std::fabs(angdiff(cur.ang, pv.ang)) / dt;                 // grados/s
		m.hist.push_back(cur);
		while (!m.hist.empty() && t - m.hist.front().t > 2.0f && m.hist.size() > 2) {
			m.hist.pop_front();
			if (m.start_i > 0)
				m.start_i--;
		}
		float energy = (v / 2.2f + vs / 1.0f + va / 140.0f) * sens; // energía de movimiento combinada
		bool is_moving = energy > 1.0f;
		bool is_still = v < 0.9f && vs < 0.5f && va < 60.0f;
#ifdef MOTION_DEBUG
		fprintf(stderr, "t=%.2f v=%.2f vs=%.2f va=%.1f mov=%d still=%d M=%d ss=%.2f\n", t, v, vs, va, is_moving, is_still, m.moving, m.still_start);
#endif
		if (!m.moving) {
			if (is_moving) {
				m.moving = true;
				// el tramo empieza en la última muestra en reposo (antes de la aceleración)
				float t0 = m.unstill_since >= 0 ? m.unstill_since : t;
				m.start_i = m.hist.size() - 2;
				while (m.start_i > 0 && m.hist[m.start_i].t >= t0 - 1e-4f)
					m.start_i--;
				m.pre_still_dur = m.still_start >= 0 ? m.hist[m.start_i].t - m.still_start : 0;
				m.stop_since = -1;
				m.unstill_since = -1;
			} else if (!is_still) {
				// aceleración o movimiento lento: la pausa se rompe solo si dura más de 0,25 s
				if (m.unstill_since < 0)
					m.unstill_since = t;
				else if (t - m.unstill_since > 0.25f)
					m.still_start = -1;
			} else {
				m.unstill_since = -1;
				if (m.still_start < 0)
					m.still_start = t;
			}
			return;
		}
		// en movimiento: termina cuando se queda quieta (≥ 60 ms) o se alarga demasiado
		if (is_still) {
			if (m.stop_since < 0)
				m.stop_since = t;
		} else
			m.stop_since = -1;
		const MotionTrack::S &a = m.hist[m.start_i];
		bool too_long = t - a.t > cfg.move_max + 0.25f;
		size_t end_i = m.hist.size() - 1;
		bool reversed = false;
		if (!too_long && m.stop_since < 0 && m.hist.size() >= 3 && m.start_i + 1 < end_i) {
			// inversión de sentido tras un tramo claro: termina la ida en la muestra anterior
			float nx = (pv.x - a.x) * A / psz, ny = (pv.y - a.y) / psz;
			float dx = (cur.x - pv.x) * A / psz, dy = (cur.y - pv.y) / psz;
			if (std::hypot(nx, ny) >= 0.6f * cfg.move_dist / sens && nx * dx + ny * dy < 0 && std::hypot(dx, dy) > 0.05f)
				reversed = true, end_i = m.hist.size() - 2;
		}
		if (!reversed && !(m.stop_since >= 0 && t - m.stop_since >= 0.06f) && !too_long)
			return;
		float pre = m.pre_still_dur;
		size_t si = m.start_i;
		if (reversed) { // la vuelta empieza aquí, sin pausa previa: no puede emitir por sí sola
			m.moving = true;
			m.start_i = end_i;
			m.pre_still_dur = 0;
			m.stop_since = -1;
		} else {
			m.moving = false;
			m.still_start = too_long ? -1 : t;
		}
		// evaluar el tramo
		const MotionTrack::S &b = m.hist[end_i];
		float dur = b.t - a.t;
		if (too_long || dur < cfg.move_min || dur > cfg.move_max || pre < cfg.pre_still || t < m.refractory_until)
			return;
		if (a.x < cfg.zone[0] || a.x > cfg.zone[2] || a.y < cfg.zone[1] || a.y > cfg.zone[3])
			return;
		float sm = 0, path = 0;
		for (size_t i = si; i <= end_i; i++) {
			sm += m.hist[i].s;
			if (i > si)
				path += std::hypot((m.hist[i].x - m.hist[i - 1].x) * A, m.hist[i].y - m.hist[i - 1].y);
		}
		sm /= (float)(end_i - si + 1);
		float Dx = (b.x - a.x) * A / sm, Dy = (b.y - a.y) / sm, D = std::hypot(Dx, Dy);
		float dang = angdiff(b.ang, a.ang), ratio = b.s / a.s;
		uint32_t ev = AIVC_E_NONE;
		if (std::fabs(dang) >= cfg.roll_deg / sens && D < 0.9f)
			ev = dang > 0 ? AIVC_E_ROLL_CW : AIVC_E_ROLL_CCW; // y hacia abajo: ángulo creciente = horario
		else if ((ratio >= 1 + (cfg.push_ratio - 1) / sens || ratio <= 1 / (1 + (cfg.push_ratio - 1) / sens)) && D < 0.9f)
			ev = ratio > 1 ? AIVC_E_PUSH : AIVC_E_PULL;
		else if (D >= cfg.move_dist / sens && path > 0 && D * sm / path >= cfg.straight) {
			if (std::fabs(Dx) >= 1.8f * std::fabs(Dy))
				ev = Dx < 0 ? AIVC_E_MOVE_LEFT : AIVC_E_MOVE_RIGHT;
			else if (std::fabs(Dy) >= 1.8f * std::fabs(Dx))
				ev = Dy < 0 ? AIVC_E_MOVE_UP : AIVC_E_MOVE_DOWN;
		}
		if (!ev)
			return;
		auto opposite = [](uint32_t e) -> uint32_t {
			switch (e) {
			case AIVC_E_MOVE_LEFT: return AIVC_E_MOVE_RIGHT;
			case AIVC_E_MOVE_RIGHT: return AIVC_E_MOVE_LEFT;
			case AIVC_E_MOVE_UP: return AIVC_E_MOVE_DOWN;
			case AIVC_E_MOVE_DOWN: return AIVC_E_MOVE_UP;
			case AIVC_E_ROLL_CW: return AIVC_E_ROLL_CCW;
			case AIVC_E_ROLL_CCW: return AIVC_E_ROLL_CW;
			case AIVC_E_PUSH: return AIVC_E_PULL;
			case AIVC_E_PULL: return AIVC_E_PUSH;
			default: return AIVC_E_NONE;
			}
		};
		if (ev == opposite(m.last_ev) && t - m.last_ev_t < cfg.return_window)
			return; // la vuelta de la mano a su sitio
		m.refractory_until = t + cfg.refractory;
		m.last_ev = ev;
		m.last_ev_t = t;
		float pdx = ev == AIVC_E_ROLL_CW || ev == AIVC_E_ROLL_CCW ? dang : ev == AIVC_E_PUSH || ev == AIVC_E_PULL ? ratio : b.x - a.x;
		emit(ev, (uint32_t)s, 0, a.x, a.y, pdx, b.y - a.y);
	}

	void step_hand(int s, float t)
	{
		HandTrack &ht = h[s];
		Classified c = classify(ht.lm, ht.pinching);
		ht.fingers = c.fingers;
		ht.pinch = std::max(0.f, std::min(1.f, 1.f - (c.pinch_ratio - 0.15f) / 0.6f));
		ht.raw = c.gesture;
		// centro de la palma (muñeca + bases de los dedos)
		ht.cx = (ht.lm[0][0] + ht.lm[5][0] + ht.lm[9][0] + ht.lm[13][0] + ht.lm[17][0]) / 5;
		ht.cy = (ht.lm[0][1] + ht.lm[5][1] + ht.lm[9][1] + ht.lm[13][1] + ht.lm[17][1]) / 5;
		motion_step(s, t);

		// estabilidad
		if (c.gesture == ht.cand)
			ht.cand_n++;
		else {
			ht.cand = c.gesture;
			ht.cand_n = 1;
		}
		int need = c.gesture == AIVC_G_PINCH ? 2 : cfg.stable_frames; // el agarre responde antes
		uint32_t before = ht.stable;
		if (ht.cand_n >= need && ht.stable != ht.cand) {
			ht.prev_stable = ht.stable;
			ht.prev_stable_t = t;
			ht.stable = ht.cand;
		}

		// agarrar y arrastrar (pellizco)
		float px = (ht.lm[4][0] + ht.lm[8][0]) / 2, py = (ht.lm[4][1] + ht.lm[8][1]) / 2;
		if (ht.stable == AIVC_G_PINCH && !ht.pinching) {
			ht.pinching = true;
			ht.pinch_x0 = ht.pinch_x = px;
			ht.pinch_y0 = ht.pinch_y = py;
			emit(AIVC_E_PINCH_START, s, 0, px, py);
		} else if (ht.pinching && ht.stable == AIVC_G_PINCH) {
			if (std::hypot(px - ht.pinch_x, py - ht.pinch_y) > cfg.pinch_deadzone * 0.25f) {
				ht.pinch_x = px;
				ht.pinch_y = py;
				float dx = px - ht.pinch_x0, dy = py - ht.pinch_y0;
				if (std::hypot(dx, dy) > cfg.pinch_deadzone)
					emit(AIVC_E_PINCH_MOVE, s, 0, px, py, dx, dy);
			}
		} else if (ht.pinching && ht.stable != AIVC_G_PINCH) {
			ht.pinching = false;
			ht.pinch_end_t = t;
			emit(AIVC_E_PINCH_END, s, 0, ht.pinch_x, ht.pinch_y, ht.pinch_x - ht.pinch_x0, ht.pinch_y - ht.pinch_y0);
		}

		// gesto estático nuevo (con espera contra repeticiones)
		if (ht.stable != before && ht.stable != AIVC_G_NONE && ht.stable != AIVC_G_PINCH) {
			// justo al soltar un agarre la mano pasa por posturas intermedias: no se convierten en acciones
			bool settling = ht.pinch_end_t > 0 && t - ht.pinch_end_t < cfg.post_pinch_quiet && ht.stable != AIVC_G_OPEN_PALM;
			if (!settling && t - ht.last_emit[ht.stable] > cfg.repeat_cooldown) {
				emit(AIVC_E_GESTURE, ht.stable, s, ht.cx, ht.cy);
				ht.last_emit[ht.stable] = t;
				seq_push(t, ht.stable);
			}
			// separar / juntar dedos: transición rápida entre pellizco y mano abierta
			if (before == AIVC_G_PINCH && ht.stable == AIVC_G_OPEN_PALM && t - ht.prev_stable_t < 0.8f)
				emit(AIVC_E_SPREAD, s, 0, ht.cx, ht.cy);
		}
		if (ht.stable == AIVC_G_PINCH && before == AIVC_G_OPEN_PALM)
			emit(AIVC_E_SQUEEZE, s, 0, ht.cx, ht.cy);

		// deslizar: solo con la mano abierta y sin agarre, desplazamiento rápido y claro en un eje
		// un salto brusco del centro entre dos fotogramas es un cambio de mano o una redetección, no un gesto
		if (!ht.path.empty() && std::hypot(ht.cx - ht.path.back()[1], ht.cy - ht.path.back()[2]) > cfg.jump_max)
			ht.path.clear();
		ht.path.push_back({t, ht.cx, ht.cy});
		while (!ht.path.empty() && t - ht.path.front()[0] > cfg.swipe_time)
			ht.path.pop_front();
		bool open = ht.stable == AIVC_G_OPEN_PALM || ht.stable == AIVC_G_FOUR || ht.raw == AIVC_G_OPEN_PALM || ht.raw == AIVC_G_FOUR;
		if (open && !ht.pinching && t > ht.swipe_until && ht.path.size() >= 4) {
			float dx = ht.cx - ht.path.front()[1], dy = ht.cy - ht.path.front()[2];
			uint32_t ev = AIVC_E_NONE;
			if (std::fabs(dx) > cfg.swipe_dist && std::fabs(dx) > 2.2f * std::fabs(dy))
				ev = dx < 0 ? AIVC_E_SWIPE_LEFT : AIVC_E_SWIPE_RIGHT;
			else if (std::fabs(dy) > cfg.swipe_dist && std::fabs(dy) > 2.2f * std::fabs(dx))
				ev = dy < 0 ? AIVC_E_SWIPE_UP : AIVC_E_SWIPE_DOWN;
			if (ev) {
				// coherencia: la mayoría de los pasos deben ir en la dirección del deslizamiento
				int good = 0, tot = 0;
				bool horiz = ev == AIVC_E_SWIPE_LEFT || ev == AIVC_E_SWIPE_RIGHT;
				float sgn = horiz ? (dx < 0 ? -1.f : 1.f) : (dy < 0 ? -1.f : 1.f);
				for (size_t k = 1; k < ht.path.size(); k++) {
					float d = horiz ? ht.path[k][1] - ht.path[k - 1][1] : ht.path[k][2] - ht.path[k - 1][2];
					if (std::fabs(d) < 0.004f)
						continue;
					tot++;
					good += d * sgn > 0;
				}
				if (tot < 3 || good < 0.75f * tot)
					ev = AIVC_E_NONE;
			}
			if (ev) {
				emit(ev, s, 0, ht.cx, ht.cy, dx, dy);
				ht.swipe_until = t + cfg.swipe_cooldown;
				ht.path.clear();
			}
		}
	}

	void two_hands(float t)
	{
		if (!(h[0].present && h[1].present) || !(h[0].pinching && h[1].pinching)) {
			two_dist0 = -1;
			return;
		}
		float d = std::hypot(h[0].pinch_x - h[1].pinch_x, h[0].pinch_y - h[1].pinch_y);
		if (two_dist0 < 0) {
			two_dist0 = d;
			return;
		}
		float ratio = two_dist0 > 1e-4f ? d / two_dist0 : 1;
		if (std::fabs(ratio - 1) > 0.04f && t - two_last_emit > 0.05f) {
			emit(ratio > 1 ? AIVC_E_HANDS_APART : AIVC_E_HANDS_CLOSER, 0, 0, 0, 0, ratio, 0);
			two_last_emit = t;
		}
	}

	void seq_push(float t, uint32_t g)
	{
		seq_hist.push_back({t, g});
		while (seq_hist.size() > 8)
			seq_hist.pop_front();
		for (size_t si = 0; si < cfg.sequences.size(); si++) {
			const auto &sq = cfg.sequences[si];
			if (sq.size() < 2 || seq_hist.size() < sq.size())
				continue;
			bool match = true;
			size_t off = seq_hist.size() - sq.size();
			for (size_t k = 0; k < sq.size() && match; k++) {
				match = seq_hist[off + k].second == sq[k];
				if (k && seq_hist[off + k].first - seq_hist[off + k - 1].first > 1.6f)
					match = false;
			}
			if (match) {
				emit(AIVC_E_SEQUENCE, (uint32_t)si, 0);
				seq_hist.clear();
				return;
			}
		}
	}
};
