/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — manos: detector de palmas + 21 puntos de la mano (modelos de MediaPipe convertidos a ONNX
// por opencv_zoo, Apache 2.0). Mismo flujo que MediaPipe Hands: detector solo cuando falta una mano y,
// mientras se ve, seguimiento con el recorte deducido de los puntos del fotograma anterior.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>
#include "ort_lite.hpp"
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

struct Img { // RGB 8 bits
	int w = 0, h = 0;
	std::vector<uint8_t> px;
	inline const uint8_t *at(int x, int y) const { return &px[((size_t)y * w + x) * 3]; }
};

// muestreo bilineal (fuera de la imagen = negro)
static inline void sample_rgb(const Img &im, float x, float y, float *out)
{
	x -= 0.5f;
	y -= 0.5f;
	int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
	float fx = x - x0, fy = y - y0;
	float acc[3] = {0, 0, 0};
	for (int dy = 0; dy < 2; dy++)
		for (int dx = 0; dx < 2; dx++) {
			int xx = x0 + dx, yy = y0 + dy;
			float wgt = (dx ? fx : 1 - fx) * (dy ? fy : 1 - fy);
			if (wgt <= 0 || xx < 0 || yy < 0 || xx >= im.w || yy >= im.h)
				continue;
			const uint8_t *p = im.at(xx, yy);
			acc[0] += wgt * p[0];
			acc[1] += wgt * p[1];
			acc[2] += wgt * p[2];
		}
	out[0] = acc[0];
	out[1] = acc[1];
	out[2] = acc[2];
}

// Transformación afín 2x3: fuente = M · destino (de píxel de la red a píxel de la imagen)
struct Affine {
	float a, b, c, d, e, f; // x = a*u + b*v + c ; y = d*u + e*v + f
	inline void map(float u, float v, float &x, float &y) const
	{
		x = a * u + b * v + c;
		y = d * u + e * v + f;
	}
};

// Recorte rotado: cuadrado de lado `side` centrado en (cx,cy), girado `rot` radianes. Salida NHWC 0..1.
static Affine warp_crop(const Img &im, float cx, float cy, float side, float rot, int N, std::vector<float> &out)
{
	float cs = std::cos(rot), sn = std::sin(rot), k = side / N;
	// (u,v) → desplazamiento en el marco girado → imagen
	Affine M{cs * k, -sn * k, 0, sn * k, cs * k, 0};
	float ou = (N / 2.0f), ov = (N / 2.0f);
	M.c = cx - (M.a * ou + M.b * ov);
	M.f = cy - (M.d * ou + M.e * ov);
	out.resize((size_t)N * N * 3);
	// con reducciones grandes, promediar 2x2 sub-muestras para no perder detalle (≈ INTER_AREA)
	bool ss = k > 1.6f;
	for (int v = 0; v < N; v++)
		for (int u = 0; u < N; u++) {
			float rgb[3] = {0, 0, 0};
			if (ss) {
				for (int q = 0; q < 4; q++) {
					float x, y, t[3];
					M.map(u + 0.25f + 0.5f * (q & 1), v + 0.25f + 0.5f * (q >> 1), x, y);
					sample_rgb(im, x, y, t);
					rgb[0] += t[0] * 0.25f;
					rgb[1] += t[1] * 0.25f;
					rgb[2] += t[2] * 0.25f;
				}
			} else {
				float x, y;
				M.map(u + 0.5f, v + 0.5f, x, y);
				sample_rgb(im, x, y, rgb);
			}
			float *o = &out[((size_t)v * N + u) * 3];
			o[0] = rgb[0] / 255.f;
			o[1] = rgb[1] / 255.f;
			o[2] = rgb[2] / 255.f;
		}
	return M;
}

struct Palm {
	float x1, y1, x2, y2; // píxeles
	float lm[7][2];
	float score;
};

static const float PALM_ANCHORS[2016][2] = {
#include "palm_anchors.inc"
};

struct PalmDetector {
	OrtModel m;
	float score_th = 0.55f, nms_th = 0.3f;
	std::vector<float> buf;

	std::vector<Palm> detect(const Img &im)
	{
		std::vector<Palm> res;
		const int N = 192;
		float ratio = std::min((float)N / im.h, (float)N / im.w);
		int rw = (int)(im.w * ratio), rh = (int)(im.h * ratio);
		int padl = (N - rw) / 2, padt = (N - rh) / 2;
		// imagen escalada y centrada con bordes negros (igual que opencv_zoo)
		Affine M{1 / ratio, 0, -padl / ratio, 0, 1 / ratio, -padt / ratio};
		buf.assign((size_t)N * N * 3, 0.f);
		for (int v = 0; v < N; v++)
			for (int u = 0; u < N; u++) {
				if (u < padl || u >= padl + rw || v < padt || v >= padt + rh)
					continue;
				float x, y, rgb[3];
				M.map(u + 0.5f, v + 0.5f, x, y);
				sample_rgb(im, x, y, rgb);
				float *o = &buf[((size_t)v * N + u) * 3];
				o[0] = rgb[0] / 255.f;
				o[1] = rgb[1] / 255.f;
				o[2] = rgb[2] / 255.f;
			}
		std::vector<std::vector<float>> outs;
		if (!m.run(buf, {1, N, N, 3}, outs) || outs.size() < 2)
			return res;
		const std::vector<float> &reg = outs[0].size() == 2016 * 18 ? outs[0] : outs[1];
		const std::vector<float> &cls = outs[0].size() == 2016 * 18 ? outs[1] : outs[0];
		float scale = (float)std::max(im.w, im.h);
		float pbx = (float)(int)(padl / ratio), pby = (float)(int)(padt / ratio);
		std::vector<Palm> cand;
		for (int i = 0; i < 2016; i++) {
			float s = 1.f / (1.f + std::exp(-cls[i]));
			if (s < score_th)
				continue;
			const float *r = &reg[(size_t)i * 18];
			float cx = r[0] / N + PALM_ANCHORS[i][0], cy = r[1] / N + PALM_ANCHORS[i][1];
			float w = r[2] / N, h = r[3] / N;
			Palm p;
			p.x1 = (cx - w / 2) * scale - pbx;
			p.y1 = (cy - h / 2) * scale - pby;
			p.x2 = (cx + w / 2) * scale - pbx;
			p.y2 = (cy + h / 2) * scale - pby;
			for (int k = 0; k < 7; k++) {
				p.lm[k][0] = (r[4 + 2 * k] / N + PALM_ANCHORS[i][0]) * scale - pbx;
				p.lm[k][1] = (r[5 + 2 * k] / N + PALM_ANCHORS[i][1]) * scale - pby;
			}
			p.score = s;
			cand.push_back(p);
		}
		std::sort(cand.begin(), cand.end(), [](const Palm &a, const Palm &b) { return a.score > b.score; });
		for (auto &c : cand) {
			bool keep = true;
			for (auto &k : res)
				if (iou(c, k) > nms_th) {
					keep = false;
					break;
				}
			if (keep)
				res.push_back(c);
			if (res.size() >= 4)
				break;
		}
		return res;
	}
	static float iou(const Palm &a, const Palm &b)
	{
		float ix = std::max(0.f, std::min(a.x2, b.x2) - std::max(a.x1, b.x1));
		float iy = std::max(0.f, std::min(a.y2, b.y2) - std::max(a.y1, b.y1));
		float in = ix * iy, ua = (a.x2 - a.x1) * (a.y2 - a.y1) + (b.x2 - b.x1) * (b.y2 - b.y1) - in;
		return ua > 0 ? in / ua : 0;
	}
};

// Región de la mano para el modelo de puntos: centro, lado del cuadrado y giro (mano vertical)
struct HandRoi {
	float cx, cy, side, rot;
};

static inline float norm_angle(float r)
{
	return r - 2 * (float)M_PI * std::floor((r + (float)M_PI) / (2 * (float)M_PI));
}

// Desde la palma detectada (como opencv_zoo: giro base de la palma → base del dedo corazón, ampliar 3x, subir 0,4)
static HandRoi roi_from_palm(const Palm &p)
{
	const float *p1 = p.lm[0], *p2 = p.lm[2];
	float rot = (float)M_PI / 2 - std::atan2(-(p2[1] - p1[1]), p2[0] - p1[0]);
	rot = norm_angle(rot);
	// puntos de la palma en el marco girado (giro alrededor del centro de la caja)
	float bcx = (p.x1 + p.x2) / 2, bcy = (p.y1 + p.y2) / 2;
	float cs = std::cos(rot), sn = std::sin(rot);
	float mnx = 1e9, mny = 1e9, mxx = -1e9, mxy = -1e9;
	for (int k = 0; k < 7; k++) {
		float dx = p.lm[k][0] - bcx, dy = p.lm[k][1] - bcy;
		float rx = cs * dx + sn * dy, ry = -sn * dx + cs * dy; // al marco vertical
		mnx = std::min(mnx, rx), mxx = std::max(mxx, rx), mny = std::min(mny, ry), mxy = std::max(mxy, ry);
	}
	float w = mxx - mnx, h = mxy - mny;
	float rcx = (mnx + mxx) / 2, rcy = (mny + mxy) / 2 - 0.4f * h;
	float side = std::max(w, h) * 3.0f;
	// de vuelta a la imagen
	HandRoi r;
	r.cx = bcx + cs * rcx - sn * rcy;
	r.cy = bcy + sn * rcx + cs * rcy;
	r.side = side;
	r.rot = rot;
	return r;
}

// Desde los 21 puntos del fotograma anterior (seguimiento, como MediaPipe: muñeca → base del corazón)
static HandRoi roi_from_landmarks(const float lm[21][3])
{
	float rot = (float)M_PI / 2 - std::atan2(-(lm[9][1] - lm[0][1]), lm[9][0] - lm[0][0]);
	rot = norm_angle(rot);
	float cs = std::cos(rot), sn = std::sin(rot);
	static const int ids[] = {0, 1, 2, 3, 5, 6, 9, 10, 13, 14, 17, 18};
	float ox = lm[0][0], oy = lm[0][1];
	float mnx = 1e9, mny = 1e9, mxx = -1e9, mxy = -1e9;
	for (int k : ids) {
		float dx = lm[k][0] - ox, dy = lm[k][1] - oy;
		float rx = cs * dx + sn * dy, ry = -sn * dx + cs * dy;
		mnx = std::min(mnx, rx), mxx = std::max(mxx, rx), mny = std::min(mny, ry), mxy = std::max(mxy, ry);
	}
	float w = mxx - mnx, h = mxy - mny;
	float rcx = (mnx + mxx) / 2, rcy = (mny + mxy) / 2 - 0.1f * h;
	HandRoi r;
	r.cx = ox + cs * rcx - sn * rcy;
	r.cy = oy + sn * rcx + cs * rcy;
	r.side = std::max(w, h) * 2.0f;
	r.rot = rot;
	return r;
}

struct HandResult {
	bool ok = false;
	float lm[21][3]; // píxeles (z en la misma escala)
	float score = 0, handed = 0;
	HandRoi roi;
};

struct HandLandmarker {
	OrtModel m;
	std::vector<float> buf;

	HandResult run(const Img &im, const HandRoi &roi)
	{
		HandResult r;
		r.roi = roi;
		const int N = 224;
		if (roi.side < 16)
			return r;
		Affine M = warp_crop(im, roi.cx, roi.cy, roi.side, roi.rot, N, buf);
		std::vector<std::vector<float>> outs;
		if (!m.run(buf, {1, N, N, 3}, outs) || outs.size() < 3)
			return r;
		// salidas: puntos (63), confianza (1), lateralidad (1), puntos 3D (63) — ordenar por tamaño
		// orden ONNX: Identity = 21 puntos, Identity_1 = lateralidad, Identity_2 = presencia de mano, Identity_3 = puntos 3D
		// (la demo de opencv_zoo los recibe reordenados por OpenCV; aquí se usan por nombre)
		const std::vector<float> *lm = nullptr, *conf = nullptr, *hand = nullptr;
		for (size_t i = 0; i < outs.size() && i < m.out_names.size(); i++) {
			const std::string &n = m.out_names[i];
			if (n == "Identity")
				lm = &outs[i];
			else if (n == "Identity_1")
				hand = &outs[i];
			else if (n == "Identity_2")
				conf = &outs[i];
		}
		if (!lm || !conf)
			return r;
		r.score = (*conf)[0];
		r.handed = hand ? (*hand)[0] : 0.5f;
		float k = roi.side / N;
		for (int i = 0; i < 21; i++) {
			float u = (*lm)[i * 3], v = (*lm)[i * 3 + 1];
			M.map(u, v, r.lm[i][0], r.lm[i][1]);
			r.lm[i][2] = (*lm)[i * 3 + 2] * k;
		}
		r.ok = true;
		return r;
	}
};
