/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — AI Reaction Studio, edición posterior: une la grabación de la cámara con el vídeo original.
//   1. Sincroniza las dos fuentes por el audio (correlación de envolventes de ataque con FFT).
//   2. Analiza la cámara con aivc-vision (rostro y expresiones) y el audio de la voz (risas, habla).
//   3. Decide cuándo destacar la reacción (director sin saltos: mínimos de tiempo y transiciones suaves).
//   4. Compone con ffmpeg (PiP, cámara redonda, pantalla dividida, 9:16 o 16:9) y subtítulos con dos estilos:
//      tu voz y los diálogos del contenido.
//   5. Conserva las pistas de audio por separado (mezcla, tu voz, contenido) y las fuentes originales.
// Se incluye desde main.cpp (usa sus utilidades: run, find_tools, write_meta, export_outputs…).
#pragma once
#include <complex>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace react {

// --- FFT radix-2 (in situ) ---
static void fft(std::vector<std::complex<double>> &a, bool inv)
{
	size_t n = a.size();
	for (size_t i = 1, j = 0; i < n; i++) {
		size_t bit = n >> 1;
		for (; j & bit; bit >>= 1)
			j ^= bit;
		j ^= bit;
		if (i < j)
			std::swap(a[i], a[j]);
	}
	for (size_t len = 2; len <= n; len <<= 1) {
		double ang = 2 * M_PI / (double)len * (inv ? -1 : 1);
		std::complex<double> wl(std::cos(ang), std::sin(ang));
		for (size_t i = 0; i < n; i += len) {
			std::complex<double> w(1);
			for (size_t k = 0; k < len / 2; k++) {
				auto u = a[i + k], v = a[i + k + len / 2] * w;
				a[i + k] = u + v;
				a[i + k + len / 2] = u - v;
				w *= wl;
			}
		}
	}
	if (inv)
		for (auto &x : a)
			x /= (double)n;
}

// envolvente de ataque a 100 Hz: subidas del log-energía (robusta al volumen y a la ecualización)
static std::vector<double> onset_env(const std::vector<float> &pcm, int rate)
{
	size_t hop = (size_t)rate / 100;
	std::vector<double> e;
	for (size_t i = 0; i + hop <= pcm.size(); i += hop) {
		double s = 0;
		for (size_t k = i; k < i + hop; k++)
			s += (double)pcm[k] * pcm[k];
		e.push_back(std::log(1e-9 + s / hop));
	}
	std::vector<double> o(e.size(), 0.0);
	for (size_t i = 1; i < e.size(); i++)
		o[i] = std::max(0.0, e[i] - e[i - 1]);
	double m = 0;
	for (double v : o)
		m += v;
	m = o.empty() ? 0 : m / o.size();
	for (double &v : o)
		v -= m;
	return o;
}

// Desfase: el segundo 0 de la cámara corresponde al segundo `offset` del contenido (puede ser negativo).
// Devuelve la confianza (pico frente al ruido de la correlación; > 6 es fiable).
static double find_offset(const std::vector<float> &content, const std::vector<float> &camera, int rate, double &conf)
{
	auto a = onset_env(content, rate), b = onset_env(camera, rate);
	conf = 0;
	if (a.size() < 200 || b.size() < 200)
		return 0;
	size_t n = 1;
	while (n < a.size() + b.size())
		n <<= 1;
	std::vector<std::complex<double>> A(n), B(n);
	for (size_t i = 0; i < a.size(); i++)
		A[i] = a[i];
	for (size_t i = 0; i < b.size(); i++)
		B[i] = b[i];
	fft(A, false);
	fft(B, false);
	for (size_t i = 0; i < n; i++)
		A[i] *= std::conj(B[i]);
	fft(A, true);
	// corr[k] = Σ a[i+k]·b[i]  → k > 0: la cámara empieza k centésimas dentro del contenido
	double best = -1e18, sum = 0, sum2 = 0;
	long bestk = 0;
	size_t cnt = 0;
	long maxlag = (long)std::max(a.size(), b.size());
	for (long k = -maxlag + 1; k < maxlag; k++) {
		// solapamiento mínimo de 10 s para que cuente
		long ov = std::min<long>((long)a.size() - std::max(0L, k), (long)b.size() + std::min(0L, k));
		if (ov < 1000)
			continue;
		double v = A[(size_t)((k % (long)n + (long)n) % (long)n)].real() / std::sqrt((double)ov);
		sum += v, sum2 += v * v, cnt++;
		if (v > best)
			best = v, bestk = k;
	}
	if (!cnt)
		return 0;
	double mean = sum / cnt, sd = std::sqrt(std::max(1e-12, sum2 / cnt - mean * mean));
	conf = (best - mean) / sd;
	return bestk / 100.0;
}

struct Opts {
	fs::path content, camera, outdir, exportdir, project;
	std::string format = "9x16", layout = "smart", lang = "auto", corner = "br";
	double offset = NAN, start = -1, end = -1;
	bool subs = true;
};

struct Emph {
	double a, b; // segundos de salida
};

static std::string smooth_terms(const std::vector<Emph> &em)
{
	// Σ suaves(t) de cada reacción destacada: subida 0,5 s, bajada 0,7 s (smoothstep), máximo 1
	if (em.empty())
		return "0";
	std::ostringstream s;
	s << "min(1,";
	for (size_t i = 0; i < em.size(); i++) {
		if (i)
			s << "+";
		std::string up = "clip((t-" + fx3(em[i].a) + ")/0.5,0,1)", dn = "clip((" + fx3(em[i].b) + "-t)/0.7,0,1)";
		s << "(" << up << "*" << up << "*(3-2*" << up << "))*(" << dn << "*" << dn << "*(3-2*" << dn << "))";
	}
	s << ")";
	return s.str();
}

static bool has_audio(const Tools &t, const fs::path &f, const fs::path &tmp)
{
	fs::path out = tmp / "probe_a.txt";
	run(t.ffprobe, {"-v", "error", "-select_streams", "a", "-show_entries", "stream=index", "-of", "csv=p=0", path_utf8(f)}, {}, out);
	std::string s = read_file(out);
	std::error_code ec;
	fs::remove(out, ec);
	return s.find_first_of("0123456789") != std::string::npos;
}

static std::vector<Word> transcribe(const Tools &t, const fs::path &wav, const fs::path &work, const std::string &name, const std::string &lang)
{
	if (t.model.empty())
		return {};
	std::vector<std::string> a = {"-m", path_utf8(t.model), "-f", path_utf8(wav), "-ml", "1", "-sow", "-oj", "-of", path_utf8(work / name), "-np", "-l", lang.empty() ? "auto" : lang};
	if (run(t.whisper, a, {}, work / ("whisper_" + name + ".log")) == 0 && fs::exists(work / (name + ".json")))
		return parse_whisper_json(work / (name + ".json"));
	return {};
}

// subtítulos con dos voces: «Voz» (tú, abajo, grande) y «Contenido» (diálogos del vídeo, arriba, en cursiva)
static void write_two_voice_ass(const fs::path &f, const std::vector<Word> &voice, const std::vector<Word> &content, int W, int H, bool vertical)
{
	std::ofstream o(f, std::ios::binary);
	int fs_voice = vertical ? 64 : 52, fs_cont = vertical ? 44 : 38;
	int mv = vertical ? (int)(H * 0.40) : 70, mc = vertical ? (int)(H * 0.05) : 40;
	o << "[Script Info]\nScriptType: v4.00+\nPlayResX: " << W << "\nPlayResY: " << H << "\nWrapStyle: 0\n\n[V4+ Styles]\n"
	  << "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
	  << "Style: Voz,Montserrat ExtraBold," << fs_voice << ",&H0000E1FF,&H00FFFFFF,&H00000000,&H64000000,-1,0,0,0,100,100,0,0,1,5,2,2,60,60," << mv << ",1\n"
	  << "Style: Contenido,Poppins ExtraBold," << fs_cont << ",&H00FFFFFF,&H00FFFFFF,&H00202020,&H78000000,0,-1,0,0,100,100,0,0,1,3,1,8,80,80," << mc << ",1\n\n"
	  << "[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";
	auto lines = [&](const std::vector<Word> &w, const char *style, int maxw) {
		size_t i = 0;
		while (i < w.size()) {
			size_t j = i;
			std::string txt;
			while (j < w.size() && (int)(j - i) < maxw && (j == i || w[j].start - w[j - 1].end < 0.6)) {
				txt += (j > i ? " " : "") + trim(w[j].text);
				j++;
			}
			double a = w[i].start, b = std::max(w[j - 1].end, a + 0.6);
			o << "Dialogue: 0," << ass_time(a) << "," << ass_time(b) << "," << style << ",,0,0,0,," << ass_escape(txt) << "\n";
			i = j;
		}
	};
	lines(content, "Contenido", 7);
	lines(voice, "Voz", 4);
}

static int main_react(Opts o)
{
	Tools t = find_tools();
	json meta;
	fs::path dir;
	bool rerender = !o.project.empty();
	if (rerender) { // volver a componer: los ajustes nuevos sustituyen a los guardados
		dir = fs::absolute(o.project);
		try {
			meta = json::parse(read_file(dir / "meta.json"));
		} catch (...) {
			std::cerr << "meta.json ilegible\n";
			return 2;
		}
		json r = meta.value("react", json::object());
		if (o.content.empty())
			o.content = aivc::from_utf8(r.value("content", ""));
		if (o.camera.empty())
			o.camera = aivc::from_utf8(r.value("camera", ""));
		if (std::isnan(o.offset) && r.contains("offset") && r.value("offset_manual", false))
			o.offset = r.value("offset", 0.0);
		o.outdir = dir.parent_path().parent_path();
		if (o.exportdir.empty())
			o.exportdir = aivc::from_utf8(meta.value("export_dir", path_utf8(o.outdir / "Exportados")));
	} else {
		std::string id = now_stamp("%Y%m%d-%H%M%S");
		std::string slug = aivc::safe_base(o.content.stem().string(), "reaccion");
		dir = o.outdir / "clips" / aivc::from_utf8(id + "_reaccion-" + slug.substr(0, 30));
		fs::create_directories(dir);
		meta = {{"id", id}, {"created", now_stamp("%Y-%m-%dT%H:%M:%S")}, {"trigger", "reaccion"}, {"type", "reaccion"}, {"type_label", "Reacción"}};
	}
	g_log.open(dir / "engine.log", std::ios::app);
	logln(std::string("aivc-engine ") + ENGINE_VERSION + " · AI Reaction Studio (edición posterior)");
	if (!fs::exists(o.content) || !fs::exists(o.camera)) {
		logln("Falta el vídeo original o la grabación de la cámara");
		meta["status"] = "error";
		meta["error"] = "Falta una de las dos fuentes";
		write_meta(dir, meta);
		return 3;
	}
	meta["status"] = "procesando";
	// las fuentes se guardan desde el principio: un proyecto que falla se puede volver a componer
	if (!meta.contains("react") || !meta["react"].is_object())
		meta["react"] = json::object();
	meta["react"]["content"] = path_utf8(o.content);
	meta["react"]["camera"] = path_utf8(o.camera);
	meta["title"] = meta.value("title", "Reacción · " + o.content.stem().string());
	write_meta(dir, meta);
	int cw, ch, kw, kh;
	double dc = probe_duration(t, o.content, dir, cw, ch), dk = probe_duration(t, o.camera, dir, kw, kh);
	bool ca = has_audio(t, o.content, dir), ka = has_audio(t, o.camera, dir);
	logln("Contenido " + fx3(dc) + " s " + std::to_string(cw) + "x" + std::to_string(ch) + (ca ? "" : " (sin audio)") + " · cámara " + fx3(dk) + " s " +
	      std::to_string(kw) + "x" + std::to_string(kh) + (ka ? "" : " (sin audio)"));
	// --- audio y sincronización ---
	int rate = 16000;
	std::vector<float> pc, pk;
	auto wav = [&](const fs::path &in, const fs::path &out) {
		return run(t.ffmpeg, {"-y", "-hide_banner", "-loglevel", "error", "-i", path_utf8(in), "-vn", "-ac", "1", "-ar", "16000", "-c:a", "pcm_s16le", path_utf8(out)}, {},
			   dir / "ffmpeg_audio.log") == 0;
	};
	if (ca && wav(o.content, dir / "content16k.wav"))
		pc = read_wav_s16_mono(dir / "content16k.wav", rate);
	if (ka && wav(o.camera, dir / "camera16k.wav"))
		pk = read_wav_s16_mono(dir / "camera16k.wav", rate);
	double conf = 0, off = 0;
	bool manual = !std::isnan(o.offset);
	if (manual)
		off = o.offset;
	else if (!pc.empty() && !pk.empty()) {
		off = find_offset(pc, pk, rate, conf);
		if (conf < 6) {
			logln("Sincronización automática poco fiable (confianza " + fx3(conf) + "): se usa 0 s; ajústala a mano");
			off = 0;
		}
	}
	logln("Desfase: la cámara empieza en el segundo " + fx3(off) + " del contenido" + (manual ? " (manual)" : " (confianza " + fx3(conf) + ")"));
	// tramo común (en tiempo del contenido)
	double c0 = std::max(0.0, off), c1 = std::min(dc, off + dk);
	if (o.start >= 0)
		c0 = std::min(c1 - 1, c0 + o.start);
	if (o.end > 0)
		c1 = std::max(c0 + 1, std::min(c1, c0 + (o.end - std::max(0.0, o.start))));
	double D = c1 - c0, k0 = c0 - off;
	if (D < 1) {
		logln("Las dos fuentes no se solapan en el tiempo");
		meta["status"] = "error";
		meta["error"] = "Las fuentes no coinciden en el tiempo";
		write_meta(dir, meta);
		return 4;
	}
	logln("Composición de " + fx3(D) + " s (contenido " + fx3(c0) + "–" + fx3(c1) + ")");

	// --- análisis de la cámara: expresiones (aivc-vision) y voz (risas/habla) ---
	std::vector<double> react_t, react_v;
	fs::path vis = exe_dir() / "aivc-vision";
#ifdef _WIN32
	vis += ".exe";
#endif
	if (o.layout != "pip" && fs::exists(vis)) {
		fs::path vj = dir / "vision_camera.json";
		if (!fs::exists(vj) || rerender == false)
			run(vis, {"--video", path_utf8(o.camera), "--fps", "5", "--out", path_utf8(vj), "--tools", path_utf8(exe_dir() / "tools")}, {}, dir / "vision.log");
		try {
			json v = json::parse(read_file(vj));
			for (auto &f : v["frames"]) {
				double tt = f.value("t", 0.0) - k0;
				if (tt < 0 || tt > D)
					continue;
				auto ex = f["expr"];
				double smile = ex[3].get<double>(), surp = ex[6].get<double>(), neutral = ex[4].get<double>();
				double r = f["face"].is_null() ? 0 : std::max({smile, surp * 1.1, (1 - neutral - 0.35) * 1.4});
				react_t.push_back(tt);
				react_v.push_back(r);
			}
			logln("Expresiones analizadas: " + std::to_string(react_t.size()) + " muestras");
		} catch (...) {
			logln("Sin análisis de expresiones (aivc-vision no respondió); se usa solo el audio");
		}
	}
	// risas / exclamaciones en la voz: energía muy por encima de la mediana
	std::vector<double> loud;
	if (!pk.empty()) {
		size_t hop = 1600; // 100 ms
		std::vector<double> e;
		for (size_t i = (size_t)std::max(0.0, k0 * rate); i + hop <= pk.size() && e.size() < (size_t)(D * 10); i += hop) {
			double s = 0;
			for (size_t k = i; k < i + hop; k++)
				s += (double)pk[k] * pk[k];
			e.push_back(10 * std::log10(1e-10 + s / hop));
		}
		std::vector<double> srt = e;
		std::sort(srt.begin(), srt.end());
		double med = srt.empty() ? -60 : srt[srt.size() / 2];
		for (double v : e)
			loud.push_back(std::min(1.0, std::max(0.0, (v - med - 8) / 12)));
	}
	// --- director: segmentos destacados con mínimos de tiempo ---
	std::vector<Emph> em;
	if (o.layout == "smart" || o.layout == "circle") {
		double acc = 0, start = -1, last_end = -100;
		for (double tt = 0; tt < D; tt += 0.2) {
			double r = 0;
			if (!react_t.empty()) {
				auto it = std::lower_bound(react_t.begin(), react_t.end(), tt);
				size_t i = std::min((size_t)(it - react_t.begin()), react_t.size() - 1);
				r = react_v[i];
			}
			size_t li = (size_t)(tt * 10);
			if (li < loud.size())
				r = std::max(r, loud[li] * 0.8);
			acc = std::min(1.5, std::max(0.0, acc + (r > 0.5 ? 0.5 : -0.12)));
			if (start < 0 && acc > 0.6 && tt - last_end > 2.5)
				start = std::max(0.0, tt - 0.6); // empezar un poco antes: escena y reacción juntas
			else if (start >= 0 && acc < 0.15 && tt - start > 3.0) {
				em.push_back({start, tt + 0.4});
				last_end = tt;
				start = -1;
			}
		}
		if (start >= 0)
			em.push_back({start, D});
		logln("Reacciones destacadas: " + std::to_string(em.size()));
	}
	// --- subtítulos con dos voces ---
	bool vertical = o.format == "9x16";
	int W = vertical ? 1080 : 1920, H = vertical ? 1920 : 1080;
	bool subs = false;
	if (o.subs) {
		std::vector<Word> wv, wc;
		auto cut = [&](const fs::path &in, double a, const fs::path &out) {
			return run(t.ffmpeg, {"-y", "-hide_banner", "-loglevel", "error", "-ss", fx3(std::max(0.0, a)), "-t", fx3(D), "-i", path_utf8(in), "-c", "copy", path_utf8(out)}, {},
				   dir / "ffmpeg_audio.log") == 0;
		};
		if (!pk.empty() && cut(dir / "camera16k.wav", k0, dir / "voz.wav"))
			wv = transcribe(t, dir / "voz.wav", dir, "voz", o.lang);
		if (!pc.empty() && cut(dir / "content16k.wav", c0, dir / "contenido.wav"))
			wc = transcribe(t, dir / "contenido.wav", dir, "contenido", o.lang);
		logln("Subtítulos: " + std::to_string(wv.size()) + " palabras tuyas, " + std::to_string(wc.size()) + " del contenido");
		if (!wv.empty() || !wc.empty()) {
			write_two_voice_ass(dir / "subs_react.ass", wv, wc, W, H, vertical);
			subs = true;
		}
	}
	// --- composición ---
	std::ostringstream fc;
	const int M = vertical ? 48 : 36;
	std::string camw;
	double smallw = vertical ? 0.62 : 0.24, largew = vertical ? 0.88 : 0.36;
	if (o.layout == "pip")
		camw = fx3(smallw * W);
	else
		camw = "(" + fx3(smallw * W) + "+" + fx3((largew - smallw) * W) + "*" + smooth_terms(em) + ")";
	bool circle = o.layout == "circle";
	int maxc = (int)(largew * W) & ~1;
	fc << "[0:v]setpts=PTS-STARTPTS,fps=30,";
	if (o.layout == "split") {
		if (vertical) {
			fc << "scale=" << W << ":" << H / 2 << ":force_original_aspect_ratio=increase,crop=" << W << ":" << H / 2 << ",setsar=1[c];"
			   << "[1:v]setpts=PTS-STARTPTS,fps=30,scale=" << W << ":" << H / 2 << ":force_original_aspect_ratio=increase,crop=" << W << ":" << H / 2
			   << ",setsar=1[k];[c][k]vstack=inputs=2[v0];";
		} else {
			fc << "scale=" << W / 2 << ":" << H << ":force_original_aspect_ratio=increase,crop=" << W / 2 << ":" << H << ",setsar=1[c];"
			   << "[1:v]setpts=PTS-STARTPTS,fps=30,scale=" << W / 2 << ":" << H << ":force_original_aspect_ratio=increase,crop=" << W / 2 << ":" << H
			   << ",setsar=1[k];[c][k]hstack=inputs=2[v0];";
		}
	} else {
		if (vertical && ch > cw) // contenido ya vertical: ocupa el cuadro entero y la cámara va encima, abajo
			fc << "scale=" << W << ":" << H << ":force_original_aspect_ratio=increase,crop=" << W << ":" << H << ",setsar=1[base];";
		else if (vertical) { // fondo difuminado + contenido arriba + cámara debajo
			fc << "split[cbg][cfg];[cbg]scale=" << W << ":" << H << ":force_original_aspect_ratio=increase,crop=" << W << ":" << H
			   << ",boxblur=24:2,eq=brightness=-0.18:saturation=0.8[bg];[cfg]scale=" << W << ":-2,setsar=1[fg];[bg][fg]overlay=x=0:y=" << (int)(H * 0.12)
			   << "[base];";
		} else
			fc << "scale=" << W << ":" << H << ":force_original_aspect_ratio=decrease,pad=" << W << ":" << H << ":(ow-iw)/2:(oh-ih)/2,setsar=1[base];";
		// cámara: recorte (16:9 o cuadrado), máscara redondeada o circular, tamaño animado
		double asp = circle ? 1.0 : 16.0 / 9.0;
		int mh = (int)std::lround(maxc / asp) & ~1;
		std::string rad = circle ? fx3(maxc / 2.0) : fx3(maxc * 0.06);
		// máscara redondeada / circular generada una sola vez (geq por fotograma sería muy lento)
		run(t.ffmpeg, {"-y", "-hide_banner", "-loglevel", "error", "-f", "lavfi", "-i", "color=c=black:s=" + std::to_string(maxc) + "x" + std::to_string(mh),
			       "-vf", "format=gray,geq=lum='255*lte(hypot(max(0,abs(X-W/2)-(W/2-" + rad + ")),max(0,abs(Y-H/2)-(H/2-" + rad + "))),"+ rad + ")'",
			       "-frames:v", "1", path_utf8(dir / "mask_react.png")},
		    {}, dir / "ffmpeg_mask.log");
		fc << "[1:v]setpts=PTS-STARTPTS,fps=30,crop='min(iw,ih*" << fx3(asp) << ")':'min(ih,iw/" << fx3(asp) << ")',scale=" << maxc << ":" << mh
		   << ",setsar=1,format=rgba[kraw];[2:v]format=gray,scale=" << maxc << ":" << mh << "[mask];"
		   << "[kraw][mask]alphamerge=shortest=1,scale=w='trunc(" << camw << "/2)*2':h=-2:eval=frame[k];";
		std::string kx, ky;
		if (vertical) {
			kx = "(W-w)/2";
			ky = "H-h-" + std::to_string((int)(H * 0.07));
		} else {
			kx = o.corner.find('l') != std::string::npos ? std::to_string(M) : "W-w-" + std::to_string(M);
			ky = o.corner.find('t') != std::string::npos ? std::to_string(M) : "H-h-" + std::to_string(M);
		}
		fc << "[base][k]overlay=x='" << kx << "':y='" << ky << "':eval=frame:shortest=1[v0];";
	}
	std::string vlab = "v0";
	if (subs) {
		fs::path fonts = exe_dir() / "fonts";
		fc << "[v0]subtitles=subs_react.ass" << (fs::exists(fonts) ? ":fontsdir='" + filter_path(fonts) + "'" : std::string()) << "[v1];";
		vlab = "v1";
	}
	fc << "[" << vlab << "]format=yuv420p[vout]";
	// audio: mezcla + pistas separadas (nunca se mezcla de forma irreversible: las fuentes quedan intactas)
	std::vector<std::string> amaps;
	if (ca && ka) {
		fc << ";[0:a]asetpts=PTS-STARTPTS,aresample=48000,volume=0.85[ca];[1:a]asetpts=PTS-STARTPTS,aresample=48000,highpass=f=70,volume=1.0[va];"
		   << "[ca][va]amix=inputs=2:duration=shortest:normalize=0,loudnorm=I=-14:TP=-1.5:LRA=11[mix];[1:a]aresample=48000[voz];[0:a]aresample=48000[cont]";
		amaps = {"[mix]", "[voz]", "[cont]"};
	} else if (ca) {
		fc << ";[0:a]aresample=48000,loudnorm=I=-14:TP=-1.5[mix]";
		amaps = {"[mix]"};
	} else if (ka) {
		fc << ";[1:a]aresample=48000,loudnorm=I=-14:TP=-1.5[mix]";
		amaps = {"[mix]"};
	}
	{
		std::ofstream gf(dir / "filtergraph_react.txt", std::ios::binary);
		gf << fc.str();
	}
	std::string fmt = vertical ? "9x16" : "16x9";
	fs::path out = dir / ("clip_" + fmt + ".mp4");
	std::vector<std::vector<std::string>> encs = {{"-c:v", "h264_nvenc", "-preset", "p5", "-rc", "vbr", "-cq", "18", "-b:v", "0", "-maxrate", "30M", "-bufsize", "60M"},
						      {"-c:v", "h264_amf", "-rc", "cqp", "-qp_i", "18", "-qp_p", "20"},
						      {"-c:v", "h264_qsv", "-global_quality", "18"},
						      {"-c:v", "libx264", "-preset", "medium", "-crf", "18"}};
	bool ok = false;
	for (auto &enc : encs) {
		std::vector<std::string> a = {"-y", "-hide_banner", "-loglevel", "error", "-ss", fx3(c0), "-t", fx3(D), "-i", path_utf8(o.content), "-ss",
					      fx3(std::max(0.0, k0)), "-t", fx3(D), "-i", path_utf8(o.camera)};
		if (o.layout != "split") {
			std::vector<std::string> mk = {"-loop", "1", "-t", fx3(D), "-i", "mask_react.png"};
			a.insert(a.end(), mk.begin(), mk.end());
		}
		// el grafo va en línea: FFmpeg 8 ya no admite -filter_complex_script (se guarda en disco solo para diagnóstico)
		std::vector<std::string> fg = {"-filter_complex", fc.str(), "-map", "[vout]"};
		a.insert(a.end(), fg.begin(), fg.end());
		for (size_t i = 0; i < amaps.size(); i++) {
			a.push_back("-map");
			a.push_back(amaps[i]);
		}
		a.insert(a.end(), enc.begin(), enc.end());
		std::vector<std::string> tail = {"-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "256k", "-t", fx3(D), "-movflags", "+faststart"};
		a.insert(a.end(), tail.begin(), tail.end());
		static const char *names[] = {"Mezcla", "Mi voz", "Contenido"};
		for (size_t i = 0; i < amaps.size(); i++) {
			a.push_back("-metadata:s:a:" + std::to_string(i));
			a.push_back(std::string("title=") + names[i]);
		}
		a.push_back(path_utf8(out));
		if (run(t.ffmpeg, a, dir, dir / ("ffmpeg_react_" + enc[1] + ".log")) == 0 && fs::exists(out) && fs::file_size(out) > 10000) {
			ok = true;
			logln("Reacción compuesta con " + enc[1]);
			break;
		}
	}
	if (!ok) {
		logln("La composición falló; ver ffmpeg_react_*.log");
		meta["status"] = "error";
		meta["error"] = "La composición falló";
		write_meta(dir, meta);
		return 5;
	}
	run(t.ffmpeg, {"-y", "-hide_banner", "-loglevel", "error", "-ss", fx3(std::min(D / 2, 5.0)), "-i", path_utf8(out), "-frames:v", "1", "-vf", "scale=360:-2", path_utf8(dir / "thumb.jpg")},
	    {}, dir / "ffmpeg_thumb.log");
	// puntuación: proporción del vídeo con reacción destacada (orientativa)
	double emph = 0;
	for (auto &e : em)
		emph += e.b - e.a;
	json emj = json::array();
	for (auto &e : em)
		emj.push_back({std::round(e.a * 100) / 100, std::round(e.b * 100) / 100});
	meta["react"] = {{"content", path_utf8(o.content)}, {"camera", path_utf8(o.camera)}, {"offset", off}, {"offset_manual", manual}, {"offset_confidence", conf},
			 {"layout", o.layout}, {"format", fmt}, {"subs", subs}, {"corner", o.corner}, {"start", o.start}, {"end", o.end}, {"emphasis", emj},
			 {"audio_tracks", amaps.size() == 3 ? json({"Mezcla", "Mi voz", "Contenido"}) : json({"Mezcla"})}};
	meta["formats"] = {fmt};
	meta["outputs"] = {"clip_" + fmt + ".mp4"};
	meta["duration_final"] = D;
	meta["duration"] = D;
	meta["source_clip"] = path_utf8(o.camera);
	meta["score"] = (int)std::lround(std::min(95.0, 50 + 100 * emph / std::max(1.0, D)));
	meta["score_note"] = "Reacción compuesta: la puntuación indica cuánto destaca tu reacción, no predice visualizaciones.";
	meta["reasons"] = json::array({{{"factor", "reaccion"}, {"valor", (int)std::lround(100 * emph / std::max(1.0, D))}, {"explicacion", std::to_string(em.size()) + " reacciones destacadas por el director"}},
				       {{"factor", "sincronia"}, {"valor", manual ? "manual" : fx3(conf)}, {"explicacion", manual ? "Desfase ajustado a mano" : (conf < 6 ? "Sin audio común: se alinearon por el principio (revisa el desfase)" : "Sincronizado por el audio")}}});
	meta["edit"] = meta.value("edit", json::object());
	ok = export_outputs(dir, meta, o.exportdir.empty() ? o.outdir / "Exportados" : o.exportdir);
	meta["status"] = ok ? "listo" : "error";
	write_meta(dir, meta);
	update_library(o.outdir, meta);
	std::error_code ec;
	for (auto n : {"content16k.wav", "camera16k.wav", "voz.wav", "contenido.wav"})
		fs::remove(dir / n, ec);
	logln(ok ? "Reacción lista" : "Reacción lista pero no se pudo exportar");
	std::cout << path_utf8(dir) << "\n";
	return ok ? 0 : 6;
}

} // namespace react
