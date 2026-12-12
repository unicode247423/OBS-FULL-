/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — motor de visión (manos, gestos, rostro y expresiones), fuera del proceso de OBS.
//
//   aivc-vision --live [--parent PID] [--config reaction_studio.json] [--gpu auto|dml|cpu]
//        Lee los fotogramas que el plugin deja en memoria compartida y publica manos, gestos y eventos.
//        Una sola instancia (mutex con nombre); se cierra si OBS se cierra o si nadie lo usa.
//   aivc-vision --image foto.png [--draw salida.png]       analiza una imagen (pruebas)
//   aivc-vision --video clip.mp4 --out linea.json [--fps 10] [--draw-dir carpeta]
//        Analiza un vídeo (edición posterior: rostro, expresiones, gestos por momento).
//
// Modelos (carpeta models/): palm_detection_mediapipe_2023feb.onnx, handpose_estimation_mediapipe_2023feb.onnx,
// facial_expression_recognition_mobilefacenet_2022july.onnx (opencv_zoo, Apache 2.0).
// Ejecución: ONNX Runtime (MIT) en CPU; DirectML (GPU, cualquier tarjeta DirectX 12) si se pide y existe.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <thread>
#include "../../engine/src/json.hpp"
#include "faces.hpp"
#include "gestures.hpp"
#include "hands.hpp"
#include "ort_lite.hpp"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

using json = nlohmann::json;
static const char *VISION_VERSION = "0.10.0";

// CPU y memoria del propio proceso, medidos por el sistema operativo (no estimados)
static void proc_usage(double wall, float &cpu_pct, float &mem_mb)
{
	static double last_wall = -1, last_cpu = 0;
	double cpu = 0;
#ifdef _WIN32
	FILETIME c, e, k, u;
	if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) {
		auto ft = [](const FILETIME &f) { return ((double)(((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime)) / 1e7; };
		cpu = ft(k) + ft(u);
	}
	typedef struct {
		DWORD cb, PageFaultCount;
		SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage, QuotaPeakNonPagedPoolUsage,
			QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage;
	} PMC;
	typedef BOOL(WINAPI * GPMI)(HANDLE, PMC *, DWORD);
	static GPMI gpmi = (GPMI)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32GetProcessMemoryInfo");
	PMC pmc{};
	pmc.cb = sizeof(pmc);
	if (gpmi && gpmi(GetCurrentProcess(), &pmc, sizeof(pmc)))
		mem_mb = (float)(pmc.WorkingSetSize / (1024.0 * 1024.0));
#else
	if (FILE *f = fopen("/proc/self/stat", "r")) {
		unsigned long ut = 0, stt = 0;
		char buf[1024];
		if (fgets(buf, sizeof(buf), f)) {
			const char *p = strrchr(buf, ')');
			if (p && sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &stt) == 2)
				cpu = (double)(ut + stt) / (double)sysconf(_SC_CLK_TCK);
		}
		fclose(f);
	}
	if (FILE *f = fopen("/proc/self/statm", "r")) {
		long pages = 0, rss = 0;
		if (fscanf(f, "%ld %ld", &pages, &rss) == 2)
			mem_mb = (float)(rss * sysconf(_SC_PAGESIZE) / (1024.0 * 1024.0));
		fclose(f);
	}
#endif
	if (last_wall >= 0 && wall > last_wall)
		cpu_pct = (float)(100.0 * (cpu - last_cpu) / (wall - last_wall));
	last_wall = wall;
	last_cpu = cpu;
}

static double now_s()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static uint64_t now_ns() { return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

static fs::path exe_dir()
{
#ifdef _WIN32
	wchar_t b[MAX_PATH];
	GetModuleFileNameW(nullptr, b, MAX_PATH);
	return fs::path(b).parent_path();
#else
	return fs::canonical("/proc/self/exe").parent_path();
#endif
}

static std::ofstream g_log;
static void logln(const std::string &s)
{
	auto t = std::time(nullptr);
	char ts[16];
	std::strftime(ts, sizeof ts, "%H:%M:%S", std::localtime(&t));
	std::string line = std::string("[") + ts + "] " + s;
	std::cerr << line << "\n";
	if (g_log)
		g_log << line << "\n" << std::flush;
}

// ---------------------------------------------------------------------------
// Tubería de visión
// ---------------------------------------------------------------------------
struct Vision {
	OrtLite ort;
	PalmDetector palm;
	HandLandmarker lmk;
	Expression fer;
	GestureEngine ge;
	bool ready = false, fer_ok = false, gpu = false;
	std::string err;
	// seguimiento por ranura (0/1)
	bool tracked[2] = {false, false};
	HandRoi roi[2];
	HandResult last[2];
	int frame_n = 0;
	// rostro y expresión
	FaceDet face;
	double face_t = -10, fer_t = -10;
	float expr[7] = {0, 0, 0, 0, 1, 0, 0};
	std::vector<float> prev_small;
	float motion = 0;
	float ms_hands = 0, ms_face = 0;

	bool init(const fs::path &dir, const std::string &gpu_mode)
	{
		fs::path ortdir = dir / "vision";
		if (!fs::exists(ortdir))
			ortdir = dir;
		if (!ort.load(ortdir)) {
			err = ort.error;
			return false;
		}
		fs::path md = dir / "models";
		if (!fs::exists(md / "palm_detection_mediapipe_2023feb.onnx"))
			md = dir / "vision" / "models";
		bool dml = gpu_mode == "dml" || gpu_mode == "gpu";
		int th = std::max(1, std::min(2, (int)std::thread::hardware_concurrency() / 4));
		if (!palm.m.open(ort, md / "palm_detection_mediapipe_2023feb.onnx", th, dml) ||
		    !lmk.m.open(ort, md / "handpose_estimation_mediapipe_2023feb.onnx", th, dml)) {
			err = ort.error;
			return false;
		}
		gpu = palm.m.gpu && lmk.m.gpu;
		fer_ok = fer.m.open(ort, md / "facial_expression_recognition_mobilefacenet_2022july.onnx", 1, false);
		ready = true;
		return true;
	}

	void recalibrate()
	{
		tracked[0] = tracked[1] = false;
		ge.h[0].reset();
		ge.h[1].reset();
		prev_small.clear();
		for (int i = 0; i < 7; i++)
			expr[i] = i == 4;
	}

	// Manos: seguimiento con la región del fotograma anterior; detector solo si falta alguna mano.
	int hands(const Img &im, bool allow_two)
	{
		frame_n++;
		int n = 0;
		for (int s = 0; s < 2; s++) {
			if (!tracked[s])
				continue;
			HandResult r = lmk.run(im, roi[s]);
			if (r.ok && r.score > 0.5f) {
				last[s] = r;
				roi[s] = roi_from_landmarks(r.lm);
				n++;
			} else
				tracked[s] = false;
		}
		int want = allow_two ? 2 : 1;
		bool need_det = n < want && (n == 0 || frame_n % 6 == 0);
		if (need_det) {
			std::vector<Palm> palms = palm.detect(im);
			if (getenv("AIVC_DEBUG"))
				for (auto &p : palms) {
					HandRoi rr = roi_from_palm(p);
					HandResult r = lmk.run(im, rr);
					fprintf(stderr, "palma %.2f caja %.0f,%.0f-%.0f,%.0f roi c=%.0f,%.0f lado=%.0f giro=%.2f → puntos %.2f\n", p.score, p.x1, p.y1,
						p.x2, p.y2, rr.cx, rr.cy, rr.side, rr.rot, r.score);
				}
			for (auto &p : palms) {
				int free_slot = !tracked[0] ? 0 : (!tracked[1] ? 1 : -1);
				if (free_slot < 0 || (!allow_two && (tracked[0] || tracked[1])))
					break;
				// no repetir una mano que ya seguimos
				float pcx = (p.x1 + p.x2) / 2, pcy = (p.y1 + p.y2) / 2;
				bool dup = false;
				for (int s = 0; s < 2; s++)
					if (tracked[s]) {
						float hx = (last[s].lm[0][0] + last[s].lm[9][0]) / 2, hy = (last[s].lm[0][1] + last[s].lm[9][1]) / 2;
						if (std::hypot(hx - pcx, hy - pcy) < roi[s].side * 0.35f)
							dup = true;
					}
				if (dup)
					continue;
				HandResult r = lmk.run(im, roi_from_palm(p));
				if (r.ok && r.score > 0.6f) {
					tracked[free_slot] = true;
					last[free_slot] = r;
					roi[free_slot] = roi_from_landmarks(r.lm);
					n++;
				}
			}
		}
		return n;
	}

	void faces_step(const Img &im, double t, bool want_expr)
	{
		if (t - face_t >= 0.1) {
			face_t = t;
			double t0 = now_s();
			auto fs_ = detect_faces(im, 320);
			face = fs_.empty() ? FaceDet{} : fs_[0];
			ms_face = (float)((now_s() - t0) * 1000);
		}
		if (want_expr && fer_ok && face.found && t - fer_t >= 0.15) {
			fer_t = t;
			float p[7];
			if (fer.run(im, face, p))
				for (int i = 0; i < 7; i++)
					expr[i] += 0.35f * (p[i] - expr[i]);
		} else if (!face.found) {
			for (int i = 0; i < 7; i++)
				expr[i] += 0.05f * ((i == 4 ? 1.f : 0.f) - expr[i]);
		}
	}

	void motion_step(const Img &im)
	{
		const int W = 64, H = 36;
		std::vector<float> s((size_t)W * H);
		for (int y = 0; y < H; y++)
			for (int x = 0; x < W; x++) {
				const uint8_t *p = im.at(std::min(im.w - 1, x * im.w / W), std::min(im.h - 1, y * im.h / H));
				s[(size_t)y * W + x] = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
			}
		if (prev_small.size() == s.size()) {
			double d = 0;
			for (size_t i = 0; i < s.size(); i++)
				d += std::fabs(s[i] - prev_small[i]);
			float m = std::min(1.f, (float)(d / s.size()) / 25.f);
			motion += 0.3f * (m - motion);
		}
		prev_small.swap(s);
	}

	// Un fotograma completo: manos → gestos → (rostro, expresión, movimiento)
	void process(const Img &im, double t, uint32_t want)
	{
		std::vector<std::pair<int, const float(*)[3]>> dets;
		static float norm[2][21][3];
		float scores[2];
		bool rights[2];
		if (want & AIVC_WANT_HANDS) {
			double t0 = now_s();
			hands(im, true);
			ms_hands = (float)((now_s() - t0) * 1000);
			for (int s = 0; s < 2; s++)
				if (tracked[s]) {
					for (int i = 0; i < 21; i++) {
						norm[s][i][0] = last[s].lm[i][0] / im.w;
						norm[s][i][1] = last[s].lm[i][1] / im.h;
						norm[s][i][2] = last[s].lm[i][2] / im.w;
					}
					scores[dets.size()] = last[s].score;
					rights[dets.size()] = last[s].handed > 0.5f;
					dets.push_back({s, norm[s]});
				}
		}
		if (im.w > 0 && im.h > 0)
			ge.cfg.aspect = (float)im.w / (float)im.h;
		ge.update((float)t, dets, scores, rights);
		if (want & (AIVC_WANT_FACE | AIVC_WANT_EXPRESSION))
			faces_step(im, t, want & AIVC_WANT_EXPRESSION);
		motion_step(im);
	}

	void fill_state(aivc_state_shm *st, const Img &im)
	{
		for (int s = 0; s < 2; s++) {
			aivc_hand &o = st->hands[s];
			const HandTrack &ht = ge.h[s];
			o.present = ht.present;
			if (!ht.present)
				continue;
			o.right = ht.right;
			o.score = ht.score;
			float mnx = 1, mny = 1, mxx = 0, mxy = 0;
			for (int i = 0; i < 21; i++) {
				for (int c = 0; c < 3; c++)
					o.lm[i][c] = ht.lm[i][c];
				mnx = std::min(mnx, ht.lm[i][0]), mxx = std::max(mxx, ht.lm[i][0]);
				mny = std::min(mny, ht.lm[i][1]), mxy = std::max(mxy, ht.lm[i][1]);
			}
			o.box[0] = mnx, o.box[1] = mny, o.box[2] = mxx, o.box[3] = mxy;
			o.gesture = ht.stable;
			o.raw_gesture = ht.raw;
			o.pinch = ht.pinch;
			o.cx = ht.cx, o.cy = ht.cy;
			o.fingers = ht.fingers;
		}
		st->face_present = face.found;
		if (face.found) {
			st->face_box[0] = face.x / im.w, st->face_box[1] = face.y / im.h;
			st->face_box[2] = (face.x + face.w) / im.w, st->face_box[3] = (face.y + face.h) / im.h;
			for (int i = 0; i < 5; i++)
				st->face_lm[i][0] = face.lm[i][0] / im.w, st->face_lm[i][1] = face.lm[i][1] / im.h;
		}
		for (int i = 0; i < 7; i++)
			st->expr[i] = expr[i];
		st->smile = expr[3];
		st->surprise = expr[6];
		st->intensity = std::min(1.f, 1.f - expr[4]);
		st->motion = motion;
		st->ms_hands = ms_hands;
		st->ms_face = ms_face;
		st->provider = gpu ? 1 : 0;
	}
};

// ---------------------------------------------------------------------------
// Configuración de gestos (reaction_studio.json: umbrales y secuencias)
// ---------------------------------------------------------------------------
static uint32_t gesture_from_id(const std::string &s)
{
	for (uint32_t g = 0; g < AIVC_G_COUNT; g++)
		if (s == aivc_gesture_id(g))
			return g;
	return AIVC_G_NONE;
}
static void load_config(const fs::path &file, GestureConfig &cfg)
{
	try {
		std::ifstream in(file);
		if (!in)
			return;
		json j = json::parse(in);
		json g = j.value("gestures", json::object());
		cfg.stable_frames = std::max(2, std::min(12, g.value("stable_frames", cfg.stable_frames)));
		cfg.repeat_cooldown = g.value("repeat_cooldown", cfg.repeat_cooldown);
		cfg.swipe_dist = g.value("swipe_distance", cfg.swipe_dist);
		cfg.pinch_deadzone = g.value("deadzone", cfg.pinch_deadzone);
		json jv = j.value("jarvis", json::object()); // Jarvis Hand Control: movimientos discretos
		cfg.sensitivity = std::clamp(jv.value("sensitivity", 1.0f), 0.3f, 3.0f);
		cfg.pre_still = std::clamp(jv.value("pre_still", 0.18f), 0.0f, 1.0f);
		cfg.move_min = std::clamp(jv.value("move_min", 0.08f), 0.03f, 0.5f);
		cfg.move_max = std::clamp(jv.value("move_max", 0.70f), cfg.move_min + 0.1f, 2.0f);
		cfg.refractory = std::clamp(jv.value("refractory", 0.45f), 0.1f, 3.0f);
		if (jv.contains("zone") && jv["zone"].is_array() && jv["zone"].size() == 4)
			for (int k = 0; k < 4; k++)
				cfg.zone[k] = std::clamp(jv["zone"][k].get<float>(), 0.0f, 1.0f);
		cfg.sequences.clear();
		for (auto &sq : j.value("sequences", json::array())) {
			std::vector<uint32_t> v;
			for (auto &x : sq.value("steps", json::array()))
				v.push_back(gesture_from_id(x.get<std::string>()));
			cfg.sequences.push_back(v);
		}
	} catch (...) {
	}
}

// ---------------------------------------------------------------------------
// Imagen / vídeo (pruebas y edición posterior)
// ---------------------------------------------------------------------------
static bool load_image(const fs::path &f, Img &im)
{
	int w, h, n;
	unsigned char *d = stbi_load(f.string().c_str(), &w, &h, &n, 3);
	if (!d)
		return false;
	im.w = w, im.h = h;
	im.px.assign(d, d + (size_t)w * h * 3);
	stbi_image_free(d);
	return true;
}

static void draw_line(Img &im, float x0, float y0, float x1, float y1, const uint8_t c[3])
{
	int n = (int)std::max(std::fabs(x1 - x0), std::fabs(y1 - y0)) + 1;
	for (int i = 0; i <= n; i++) {
		int x = (int)(x0 + (x1 - x0) * i / n), y = (int)(y0 + (y1 - y0) * i / n);
		for (int dy = -1; dy <= 1; dy++)
			for (int dx = -1; dx <= 1; dx++) {
				int xx = x + dx, yy = y + dy;
				if (xx >= 0 && yy >= 0 && xx < im.w && yy < im.h)
					memcpy(&im.px[((size_t)yy * im.w + xx) * 3], c, 3);
			}
	}
}
static void draw_hand(Img &im, const float lm[21][3], bool norm)
{
	static const int E[][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {0, 5}, {5, 6}, {6, 7}, {7, 8}, {5, 9}, {9, 10}, {10, 11}, {11, 12},
				   {9, 13}, {13, 14}, {14, 15}, {15, 16}, {13, 17}, {0, 17}, {17, 18}, {18, 19}, {19, 20}};
	const uint8_t col[3] = {255, 122, 26}, dot[3] = {255, 255, 255};
	float sx = norm ? im.w : 1, sy = norm ? im.h : 1;
	for (auto &e : E)
		draw_line(im, lm[e[0]][0] * sx, lm[e[0]][1] * sy, lm[e[1]][0] * sx, lm[e[1]][1] * sy, col);
	for (int i = 0; i < 21; i++)
		draw_line(im, lm[i][0] * sx - 1, lm[i][1] * sy, lm[i][0] * sx + 1, lm[i][1] * sy, dot);
}

static json hand_json(const HandTrack &h)
{
	json lm = json::array();
	for (int i = 0; i < 21; i++)
		lm.push_back({std::round(h.lm[i][0] * 1000) / 1000, std::round(h.lm[i][1] * 1000) / 1000});
	return {{"gesture", aivc_gesture_id(h.stable)}, {"raw", aivc_gesture_id(h.raw)}, {"pinch", std::round(h.pinch * 100) / 100},
		{"right", h.right}, {"score", std::round(h.score * 100) / 100}, {"cx", h.cx}, {"cy", h.cy}, {"fingers", h.fingers}, {"lm", lm}};
}

static int image_main(const fs::path &file, const fs::path &draw, Vision &v)
{
	Img im;
	if (!load_image(file, im)) {
		std::cerr << "no se pudo leer la imagen\n";
		return 2;
	}
	// imagen suelta: detector siempre, y unas pasadas de seguimiento para estabilizar los gestos
	json out = json::array();
	for (int it = 0; it < 6; it++)
		v.process(im, it * 0.033, AIVC_WANT_HANDS | AIVC_WANT_FACE | AIVC_WANT_EXPRESSION);
	json hands = json::array();
	for (int s = 0; s < 2; s++)
		if (v.ge.h[s].present) {
			hands.push_back(hand_json(v.ge.h[s]));
			if (!draw.empty())
				draw_hand(im, v.ge.h[s].lm, true);
		}
	json r = {{"file", file.filename().string()}, {"w", im.w}, {"h", im.h}, {"hands", hands}, {"ms_hands", v.ms_hands},
		  {"face", v.face.found}, {"expr", std::vector<float>(v.expr, v.expr + 7)}};
	std::cout << r.dump() << "\n";
	if (!draw.empty())
		stbi_write_png(draw.string().c_str(), im.w, im.h, 3, im.px.data(), im.w * 3);
	return 0;
}

static std::string q(const std::string &s) { return "\"" + s + "\""; }

static int video_main(const fs::path &file, const fs::path &out, double fps, const fs::path &draw_dir, const fs::path &tools, Vision &v)
{
	fs::path ffmpeg = tools / "ffmpeg", ffprobe = tools / "ffprobe";
#ifdef _WIN32
	ffmpeg += ".exe";
	ffprobe += ".exe";
#endif
	if (!fs::exists(ffmpeg))
		ffmpeg = "ffmpeg", ffprobe = "ffprobe";
	int W = 640, H = 360;
	{
		std::string cmd = q(ffprobe.string()) + " -v error -select_streams v:0 -show_entries stream=width,height -of csv=p=0 " + q(file.string());
#ifdef _WIN32
		cmd = "\"" + cmd + "\"";
		FILE *p = _popen(cmd.c_str(), "r");
#else
		FILE *p = popen(cmd.c_str(), "r");
#endif
		int sw = 0, sh = 0;
		if (p && fscanf(p, "%d,%d", &sw, &sh) == 2 && sw > 0 && sh > 0)
			H = std::max(2, (int)std::lround(W * (double)sh / sw / 2) * 2);
		if (p)
#ifdef _WIN32
			_pclose(p);
#else
			pclose(p);
#endif
	}
	std::string cmd = q(ffmpeg.string()) + " -v error -i " + q(file.string()) + " -vf fps=" + std::to_string(fps) + ",scale=" +
			  std::to_string(W) + ":" + std::to_string(H) + " -f rawvideo -pix_fmt rgb24 -";
#ifdef _WIN32
	cmd = "\"" + cmd + "\"";
	FILE *p = _popen(cmd.c_str(), "rb");
#else
	FILE *p = popen(cmd.c_str(), "r");
#endif
	if (!p)
		return 3;
	Img im;
	im.w = W, im.h = H;
	im.px.resize((size_t)W * H * 3);
	json frames = json::array(), events = json::array();
	int n = 0;
	double tsum = 0;
	while (fread(im.px.data(), 1, im.px.size(), p) == im.px.size()) {
		double t = n / fps;
		double t0 = now_s();
		v.process(im, t, AIVC_WANT_HANDS | AIVC_WANT_FACE | AIVC_WANT_EXPRESSION);
		tsum += now_s() - t0;
		json hands = json::array();
		for (int s = 0; s < 2; s++)
			if (v.ge.h[s].present) {
				json hj = hand_json(v.ge.h[s]);
				hj.erase("lm");
				hands.push_back(hj);
			}
		for (auto &e : v.ge.out)
			events.push_back({{"t", std::round(t * 100) / 100}, {"type", aivc_event_id(e.type)},
					  {"gesture", e.type == AIVC_E_GESTURE ? aivc_gesture_id(e.a) : ""}, {"hand", e.type == AIVC_E_GESTURE ? e.b : e.a},
					  {"x", e.x}, {"y", e.y}, {"dx", e.dx}, {"dy", e.dy}});
		json fj = nullptr;
		if (v.face.found)
			fj = {std::round(v.face.x / W * 1000) / 1000, std::round(v.face.y / H * 1000) / 1000, std::round(v.face.w / W * 1000) / 1000,
			      std::round(v.face.h / H * 1000) / 1000};
		json ex = json::array();
		for (int i = 0; i < 7; i++)
			ex.push_back(std::round(v.expr[i] * 1000) / 1000);
		frames.push_back({{"t", std::round(t * 100) / 100}, {"hands", hands}, {"face", fj}, {"expr", ex}, {"motion", std::round(v.motion * 1000) / 1000}});
		if (!draw_dir.empty() && n % std::max(1, (int)fps) == 0) {
			Img c = im;
			for (int s = 0; s < 2; s++)
				if (v.ge.h[s].present)
					draw_hand(c, v.ge.h[s].lm, true);
			fs::create_directories(draw_dir);
			char nm[64];
			snprintf(nm, sizeof nm, "f%05d.png", n);
			stbi_write_png((draw_dir / nm).string().c_str(), W, H, 3, c.px.data(), W * 3);
		}
		n++;
	}
#ifdef _WIN32
	_pclose(p);
#else
	pclose(p);
#endif
	json res = {{"version", VISION_VERSION}, {"file", file.string()}, {"fps", fps}, {"w", W}, {"h", H}, {"frames_analyzed", n},
		    {"ms_per_frame", n ? std::round(tsum / n * 10000) / 10 : 0}, {"provider", v.gpu ? "directml" : "cpu"},
		    {"expr_labels", {"angry", "disgust", "fearful", "happy", "neutral", "sad", "surprised"}}, {"events", events}, {"frames", frames}};
	std::ofstream o(out, std::ios::binary);
	o << res.dump();
	std::cout << "frames " << n << " eventos " << events.size() << " ms/fotograma " << res["ms_per_frame"] << "\n";
	return n ? 0 : 4;
}

// ---------------------------------------------------------------------------
// Memoria compartida (Windows: objetos con nombre; Linux: /dev/shm, solo para pruebas)
// ---------------------------------------------------------------------------
struct Shm {
	void *p = nullptr;
#ifdef _WIN32
	HANDLE h = nullptr;
	bool open(const wchar_t *name, size_t sz, bool create)
	{
		h = create ? CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)sz, name)
			   : OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
		if (!h)
			return false;
		p = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sz);
		return p != nullptr;
	}
#else
	bool open(const wchar_t *name, size_t sz, bool create)
	{
		std::wstring w(name);
		std::string n = "/dev/shm/" + std::string(w.begin() + w.find(L'\\') + 1, w.end());
		int fd = ::open(n.c_str(), create ? (O_RDWR | O_CREAT) : O_RDWR, 0666);
		if (fd < 0)
			return false;
		if (create && ftruncate(fd, (off_t)sz) != 0)
			return false;
		p = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		::close(fd);
		return p != MAP_FAILED;
	}
#endif
};

static bool parent_alive(uint32_t pid)
{
	if (!pid)
		return true;
#ifdef _WIN32
	HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
	if (!h)
		return false;
	bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
	CloseHandle(h);
	return alive;
#else
	return kill((pid_t)pid, 0) == 0;
#endif
}

static int live_main(Vision &v, uint32_t parent, const fs::path &config)
{
#ifdef _WIN32
	HANDLE mtx = CreateMutexW(nullptr, TRUE, AIVC_VISION_MUTEX);
	if (GetLastError() == ERROR_ALREADY_EXISTS) {
		logln("Ya hay un motor de visión en marcha");
		return 0;
	}
	SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
#endif
	Shm fshm, sshm;
	// el plugin crea la memoria del fotograma; esperar hasta 10 s a que exista
	for (int i = 0; i < 100 && !fshm.open(AIVC_SHM_FRAME, sizeof(aivc_frame_shm), false); i++)
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	if (!fshm.p) {
		logln("No hay memoria de fotogramas del plugin");
		return 3;
	}
	if (!sshm.open(AIVC_SHM_STATE, sizeof(aivc_state_shm), true)) {
		logln("No se pudo crear la memoria de estado");
		return 3;
	}
	auto *fr = (aivc_frame_shm *)fshm.p;
	auto *st = (aivc_state_shm *)sshm.p;
	memset((void *)st, 0, sizeof(*st));
	st->magic = AIVC_VISION_MAGIC;
	st->version = 1;
#ifdef _WIN32
	st->engine_pid = GetCurrentProcessId();
#else
	st->engine_pid = (uint32_t)getpid();
#endif
	st->status = v.ready ? 1 : 3;
	snprintf(st->message, sizeof st->message, "%s", v.ready ? (v.gpu ? "Listo (GPU DirectML)" : "Listo (CPU)") : v.err.c_str());
	if (!v.ready)
		return 4;
	uint32_t last_seq = 0, last_cseq = 0, last_recal = fr->recalibrate, event_id = 0;
	double last_frame_t = now_s(), last_parent = 0, last_cfg = 0, fps_t = now_s(), last_content = 0;
	int fps_n = 0;
	fs::file_time_type cfg_time{};
	Img im, cim;
	logln(std::string("Motor de visión listo · ONNX Runtime ") + v.ort.version + (v.gpu ? " · DirectML" : " · CPU"));
	while (true) {
		double t = now_s();
		if (t - last_parent > 1.0) {
			last_parent = t;
			if (!parent_alive(parent ? parent : fr->plugin_pid)) {
				logln("OBS se cerró: el motor de visión termina");
				break;
			}
		}
		if (fr->stop) {
			logln("El plugin pidió cerrar el motor de visión");
			break;
		}
		if (!config.empty() && t - last_cfg > 1.0) { // releer la configuración si cambia
			last_cfg = t;
			std::error_code ec;
			auto mt = fs::last_write_time(config, ec);
			if (!ec && mt != cfg_time) {
				cfg_time = mt;
				load_config(config, v.ge.cfg);
			}
		}
		uint32_t want = fr->want;
		if (!want) { // nadie lo usa: casi sin consumo
			if (t - last_frame_t > 120) {
				logln("Sin uso durante 2 minutos: el motor de visión termina");
				break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			continue;
		}
		if (fr->recalibrate != last_recal) {
			last_recal = fr->recalibrate;
			v.recalibrate();
			logln("Recalibrado");
		}
		uint32_t seq = fr->seq;
		if (seq == last_seq || (seq & 1) || !fr->w || !fr->h || fr->w > AIVC_FRAME_MAX_W || fr->h > AIVC_FRAME_MAX_H) {
			if (t - last_frame_t > 3)
				st->status = 2;
			std::this_thread::sleep_for(std::chrono::milliseconds(3));
			continue;
		}
		// copiar el fotograma (RGBA → RGB) y comprobar que no cambió a mitad
		uint32_t w = fr->w, h = fr->h;
		uint64_t fts = fr->ts_ns;
		im.w = (int)w, im.h = (int)h;
		im.px.resize((size_t)w * h * 3);
		const uint8_t *src = fr->rgba;
		for (size_t i = 0, n = (size_t)w * h; i < n; i++) {
			im.px[i * 3] = src[i * 4];
			im.px[i * 3 + 1] = src[i * 4 + 1];
			im.px[i * 3 + 2] = src[i * 4 + 2];
		}
		if (fr->seq != seq)
			continue;
		last_seq = seq;
		last_frame_t = t;
		v.process(im, t, want);
		// contenido (para no tapar lo importante): como mucho 2 veces por segundo
		bool content_now = (want & AIVC_WANT_CONTENT) && fr->cseq != last_cseq && !(fr->cseq & 1) && fr->cw && t - last_content > 0.5;
		float busy[4], cface[4];
		if (content_now) {
			last_content = t;
			last_cseq = fr->cseq;
			cim.w = (int)fr->cw, cim.h = (int)fr->ch;
			cim.px.resize((size_t)cim.w * cim.h * 3);
			for (size_t i = 0, n = (size_t)cim.w * cim.h; i < n; i++)
				for (int c = 0; c < 3; c++)
					cim.px[i * 3 + c] = fr->content_rgba[i * 4 + c];
			content_corners(cim, busy, cface);
		}
		fps_n++;
		if (t - fps_t >= 1.0) {
			st->fps = (float)(fps_n / (t - fps_t));
			fps_n = 0;
			fps_t = t;
			proc_usage(t, st->cpu_pct, st->mem_mb);
		}
		// publicar (contador de secuencia: impar mientras se escribe)
		st->seq++;
		std::atomic_thread_fence(std::memory_order_release);
		st->frame_ts_ns = fts;
		st->updated_ns = now_ns();
		st->status = 1;
		v.fill_state(st, im);
		if (content_now) {
			for (int i = 0; i < 4; i++)
				st->content_busy[i] = busy[i], st->content_face[i] = cface[i];
			st->content_valid = 1;
		}
		for (auto &e : v.ge.out) {
			aivc_event_rec r = e;
			r.id = ++event_id;
			r.ts_ns = fts;
			st->events[r.id % AIVC_EVENTS] = r;
			st->event_head = r.id;
		}
		std::atomic_thread_fence(std::memory_order_release);
		st->seq++;
	}
	st->status = 0;
	snprintf(st->message, sizeof st->message, "Detenido");
#ifdef _WIN32
	if (mtx)
		CloseHandle(mtx);
#endif
	return 0;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **wargv)
{
	std::vector<std::string> args;
	for (int i = 1; i < argc; i++) {
		int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
		std::string s(n > 0 ? n - 1 : 0, '\0');
		WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s.data(), n, nullptr, nullptr);
		args.push_back(s);
	}
#else
int main(int argc, char **argv)
{
	std::vector<std::string> args(argv + 1, argv + argc);
#endif
	auto arg = [&](const char *k, const std::string &def = "") {
		for (size_t i = 0; i + 1 < args.size(); i++)
			if (args[i] == k)
				return args[i + 1];
		return def;
	};
	auto has = [&](const char *k) { return std::find(args.begin(), args.end(), k) != args.end(); };
	auto u8p = [](const std::string &s) { return fs::u8path(s); };
	fs::path dir = exe_dir();
	std::string logf = arg("--log");
	if (!logf.empty())
		g_log.open(u8p(logf), std::ios::app);
	Vision v;
	std::string gpu = arg("--gpu", "cpu");
	if (!v.init(arg("--root").empty() ? dir : u8p(arg("--root")), gpu))
		logln("Motor de visión no disponible: " + v.err);
	fs::path cfg = arg("--config").empty() ? fs::path() : u8p(arg("--config"));
	if (!cfg.empty())
		load_config(cfg, v.ge.cfg);
	if (has("--live"))
		return live_main(v, (uint32_t)std::atoi(arg("--parent", "0").c_str()), cfg);
	if (!v.ready)
		return 5;
	if (!arg("--image").empty())
		return image_main(u8p(arg("--image")), arg("--draw").empty() ? fs::path() : u8p(arg("--draw")), v);
	if (!arg("--video").empty())
		return video_main(u8p(arg("--video")), u8p(arg("--out", "vision.json")), std::atof(arg("--fps", "10").c_str()),
				  arg("--draw-dir").empty() ? fs::path() : u8p(arg("--draw-dir")), arg("--tools").empty() ? dir / "tools" : u8p(arg("--tools")), v);
	std::cout << "aivc-vision " << VISION_VERSION << " · ONNX Runtime " << v.ort.version << (v.gpu ? " (DirectML)" : " (CPU)") << "\n";
	return 0;
}
