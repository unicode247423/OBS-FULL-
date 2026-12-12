/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// Renderizado profesional bajo demanda («Render PRO»).
//
// Lo pide el creador desde el panel para UNA grabación o clip; nunca se ejecuta solo al terminar de grabar.
// Nunca modifica ni borra el original: escribe un archivo nuevo (<nombre>_PRO.mp4, sin sobrescribir) en la carpeta elegida.
//
// Cadena:
//   audio  → limpieza (paso alto, reducción de ruido, compresor suave) + loudnorm de DOS pasadas a -14 LUFS / -1 dBTP
//   vídeo  → reducción de ruido temporal ligera, escalado lanczos de alta precisión (hasta 4K para que YouTube
//            entregue su códec de más calidad), color (natural/vivo/cine), nitidez adaptada, anti-bandas y
//            codificación de alta calidad (HEVC o H.264; NVENC p7 multipase → AMF → QSV → x265/x264 lentos)
//   salida → MP4 con faststart, BT.709, AAC 320 kb/s 48 kHz
//
// Progreso: --status <archivo.json> (fase y duración) y el progreso de ffmpeg en <archivo.json>.ffprog
//   aivc-engine --master <entrada> --out <carpeta> [--preset <json>] [--status <archivo>]

static std::string mst_fmt(double v)
{
	char b[32];
	snprintf(b, sizeof(b), "%.3f", v);
	return b;
}

static void mst_status(const fs::path &st, const json &j)
{
	if (st.empty())
		return;
	std::error_code ec;
	fs::path tmp = st;
	tmp += ".tmp";
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		f << j.dump();
	}
	fs::rename(tmp, st, ec);
}

// JSON de loudnorm (primera pasada) dentro del registro de ffmpeg
static json mst_loud_json(const std::string &log)
{
	size_t e = log.rfind('}');
	if (e == std::string::npos)
		return json();
	size_t b = log.rfind('{', e);
	if (b == std::string::npos)
		return json();
	try {
		return json::parse(log.substr(b, e - b + 1));
	} catch (...) {
		return json();
	}
}

// filtros disponibles en el ffmpeg instalado (se comprueba una vez)
static bool mst_has_filter(const Tools &t, const fs::path &work, const std::string &name)
{
	static std::string list;
	if (list.empty()) {
		fs::path f = work / "filters.txt";
		run(t.ffmpeg, {"-hide_banner", "-filters"}, {}, f);
		list = read_file(f);
		if (list.empty())
			list = " ";
	}
	return list.find(" " + name + " ") != std::string::npos;
}

// Análisis rápido de la imagen (8 fotogramas repartidos): brillo medio, rango de tonos y saturación.
// Con esto se decide cuánto corregir — como «Ajuste automático / Re-iluminar» de CapCut, pero sin pasarse.
struct MstLook {
	double yavg = 0, ylow = 0, yhigh = 0, sat = 0;
	int n = 0;
};
static MstLook mst_analyze(const Tools &t, const fs::path &in, const fs::path &work, double start, double len)
{
	MstLook L;
	for (int i = 1; i <= 8; i++) {
		double ts = start + len * i / 9.0;
		fs::path f = work / ("look" + std::to_string(i) + ".txt");
		run(t.ffmpeg, {"-hide_banner", "-loglevel", "error", "-ss", mst_fmt(ts), "-i", path_utf8(in), "-frames:v", "1", "-vf",
			       "scale=320:-2,signalstats,metadata=print:file=" + path_utf8(f).substr(path_utf8(f).find_last_of("/\\") + 1), "-f", "null", "-"},
		    work, work / "look.log");
		std::string s = read_file(f);
		auto val = [&](const char *k) {
			size_t p = s.find(std::string("lavfi.signalstats.") + k + "=");
			return p == std::string::npos ? -1.0 : std::atof(s.c_str() + p + strlen(k) + 19);
		};
		double ya = val("YAVG"), yl = val("YLOW"), yh = val("YHIGH"), sa = val("SATAVG");
		if (ya < 0)
			continue;
		L.yavg += ya;
		L.ylow += yl;
		L.yhigh += yh;
		L.sat += sa;
		L.n++;
	}
	if (L.n) {
		L.yavg /= L.n;
		L.ylow /= L.n;
		L.yhigh /= L.n;
		L.sat /= L.n;
	}
	return L;
}

static int master_main(const fs::path &in0, const fs::path &outdir0, const json &p, const fs::path &status)
{
#ifdef _WIN32
	SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS); /* OBS sigue fluido; ffmpeg hereda la prioridad */
#endif
	fs::path in = fs::absolute(in0);
	std::error_code ec;
	if (!fs::exists(in, ec)) {
		mst_status(status, {{"phase", "error"}, {"error", "el archivo no existe"}});
		std::cerr << "no existe: " << path_utf8(in) << "\n";
		return 2;
	}
	fs::path outdir = outdir0.empty() ? in.parent_path() : fs::absolute(outdir0);
	fs::create_directories(outdir, ec);
	fs::path work = fs::temp_directory_path(ec) / ("aivc_master_" + now_stamp("%Y%m%d_%H%M%S"));
	fs::create_directories(work, ec);
	g_log.open(work / "master.log", std::ios::app);
	Tools t = find_tools();

	// ---- preajustes
	std::string quality = p.value("quality", "maximo");       // maximo | alto | rapido
	std::string codec = p.value("codec", "hevc");             // hevc | h264
	std::string res = p.value("resolution", "auto");          // auto | original | 1080p | 1440p | 4k
	std::string color = p.value("color", "auto");             // auto | natural | vivo | cine | ninguno
	double fps_out = p.value("fps", 0.0);                     // 0 = el del original
	bool clean_audio = p.value("clean_audio", true);
	bool loud = p.value("loudnorm", true);
	bool vdenoise = p.value("video_denoise", true);
	double sharpen = std::clamp(p.value("sharpen", 0.5), 0.0, 1.5);
	bool deflicker = p.value("deflicker", false);
	bool enhance_voice = p.value("enhance_voice", true);
	double t_start = std::max(0.0, p.value("start", 0.0)), t_end = p.value("end", 0.0);

	int w = 0, h = 0;
	double dur = probe_duration(t, in, work, w, h);
	if (dur <= 0 || w <= 0) {
		mst_status(status, {{"phase", "error"}, {"error", "no se pudo leer el vídeo"}});
		return 3;
	}
	if (t_end <= 0 || t_end > dur)
		t_end = dur;
	double len = std::max(0.1, t_end - t_start);
	bool has_audio = false;
	{
		fs::path pj = work / "streams.json";
		run(t.ffprobe, {"-v", "error", "-show_streams", "-of", "json", path_utf8(in)}, {}, pj);
		try {
			json sj = json::parse(read_file(pj));
			for (auto &s : sj["streams"])
				if (s.value("codec_type", "") == "audio")
					has_audio = true;
		} catch (...) {
		}
	}

	// tamaño de salida: el lado corto manda (vale para horizontal y vertical)
	bool portrait = h > w;
	int short_in = portrait ? w : h;
	int short_out = res == "4k" ? 2160 : res == "1440p" ? 1440 : res == "1080p" ? 1080 : res == "auto" ? std::max(short_in, 1080) : short_in;
	int ow, oh;
	if (portrait) {
		ow = short_out;
		oh = (int)std::lround((double)h * short_out / w);
	} else {
		oh = short_out;
		ow = (int)std::lround((double)w * short_out / h);
	}
	ow += ow & 1;
	oh += oh & 1;
	bool upscale = short_out > short_in;

	std::vector<std::string> trim;
	if (t_start > 0.01)
		trim = {"-ss", mst_fmt(t_start)};
	std::vector<std::string> to = {"-t", mst_fmt(len)};

	mst_status(status, {{"phase", "audio"}, {"duration", len}, {"width", ow}, {"height", oh}, {"input", path_utf8(in)}});
	logln("Render PRO: " + path_utf8(in) + " (" + std::to_string(w) + "x" + std::to_string(h) + ", " + mst_fmt(dur) + " s) → " +
	      std::to_string(ow) + "x" + std::to_string(oh) + " " + codec + " " + quality);

	// ---- audio: limpieza + medición de sonoridad (1.ª pasada)
	// «Mejorar voz»: quita graves de mesa/ventilador, ruido de fondo, sibilancias; presencia y menos «barro»; compresión suave
	std::string aclean = "anull";
	if (clean_audio) {
		aclean = "highpass=f=75,afftdn=nf=-27:tn=1";
		if (enhance_voice) {
			if (mst_has_filter(t, work, "deesser"))
				aclean += ",deesser=i=0.35:m=0.5:f=0.5";
			aclean += ",equalizer=f=250:t=q:w=1.0:g=-1.5,equalizer=f=3500:t=q:w=1.2:g=2";
		}
		aclean += ",acompressor=threshold=-20dB:ratio=2.5:attack=15:release=180:makeup=2";
	}
	std::string achain = aclean;
	if (has_audio && loud) {
		std::vector<std::string> a1 = {"-hide_banner", "-nostats"};
		a1.insert(a1.end(), trim.begin(), trim.end());
		a1.insert(a1.end(), {"-i", path_utf8(in)});
		a1.insert(a1.end(), to.begin(), to.end());
		a1.insert(a1.end(), {"-vn", "-af", aclean + ",loudnorm=I=-14:TP=-1.0:LRA=11:print_format=json", "-f", "null", "-"});
		run(t.ffmpeg, a1, work, work / "loud1.log");
		json m = mst_loud_json(read_file(work / "loud1.log"));
		if (m.is_object() && m.contains("input_i")) {
			achain = aclean + ",loudnorm=I=-14:TP=-1.0:LRA=11:measured_I=" + m.value("input_i", "-23") + ":measured_TP=" + m.value("input_tp", "-2") +
				 ":measured_LRA=" + m.value("input_lra", "7") + ":measured_thresh=" + m.value("input_thresh", "-33") +
				 ":offset=" + m.value("target_offset", "0") + ":linear=true";
			logln("Sonoridad medida: " + m.value("input_i", "?") + " LUFS → -14 LUFS (dos pasadas)");
		} else {
			achain = aclean + ",loudnorm=I=-14:TP=-1.0:LRA=11";
			logln("Sonoridad: una pasada (no se pudo medir)");
		}
	}
	if (has_audio)
		achain += ",aresample=48000";

	// ---- vídeo
	std::string vf;
	auto add = [&](const std::string &f) { vf += (vf.empty() ? "" : ",") + f; };
	json decisions = json::array();
	MstLook L;
	if (color == "auto" || vdenoise) {
		mst_status(status, {{"phase", "analisis"}, {"duration", len}});
		L = mst_analyze(t, in, work, t_start, len);
		logln("Análisis: brillo " + mst_fmt(L.yavg) + ", tonos " + mst_fmt(L.ylow) + "–" + mst_fmt(L.yhigh) + ", saturación " + mst_fmt(L.sat) +
		      " (" + std::to_string(L.n) + " fotogramas)");
	}
	bool dark = L.n && L.yavg < 80;
	if (deflicker && mst_has_filter(t, work, "deflicker")) {
		add("deflicker=size=5:mode=pm");
		decisions.push_back("quitar parpadeo");
	}
	if (vdenoise) { // «Reducir ruido de imagen»: más fuerte solo con poca luz o resoluciones bajas
		if (dark || short_in < 720) {
			add("hqdn3d=2.4:2.0:6:6");
			decisions.push_back("ruido de imagen: medio (poca luz)");
		} else {
			add(short_in >= 1440 ? "hqdn3d=1.0:0.8:3:3" : "hqdn3d=1.4:1.1:4:4");
			decisions.push_back("ruido de imagen: suave");
		}
	}
	if (ow != w || oh != h)
		add("scale=" + std::to_string(ow) + ":" + std::to_string(oh) + ":flags=lanczos+accurate_rnd+full_chroma_int");
	if (color == "auto" && L.n) {
		// «Re-iluminar»: escenas oscuras suben medios tonos; muy claras bajan un poco
		double g = 1.0;
		if (L.yavg < 85)
			g = 1.0 + std::min(0.22, (85 - L.yavg) / 180.0);
		else if (L.yavg > 175)
			g = 0.95;
		// «Ajuste automático»: si los tonos no usan todo el rango, se estiran un poco (con suavizado temporal, sin saltos)
		double range = L.yhigh - L.ylow;
		std::string eqs = "eq=gamma=" + mst_fmt(g) + ":contrast=1.03";
		if (range < 200 && mst_has_filter(t, work, "normalize")) {
			add("normalize=blackpt=black:whitept=white:smoothing=30:independence=0:strength=" + mst_fmt(range < 160 ? 0.35 : 0.2));
			decisions.push_back("niveles automáticos");
		}
		add(eqs);
		if (g != 1.0)
			decisions.push_back(g > 1 ? "re-iluminar escenas oscuras" : "bajar sobreexposición");
		// «Hacer que resalte»: saturación inteligente (protege pieles) más fuerte si la imagen está apagada
		if (mst_has_filter(t, work, "vibrance"))
			add("vibrance=intensity=" + mst_fmt(L.sat < 25 ? 0.22 : 0.10));
		decisions.push_back(L.sat < 25 ? "color: realzar (imagen apagada)" : "color: realce suave");
	} else if (color == "vivo")
		add("eq=contrast=1.05:saturation=1.10:gamma=1.01,vibrance=intensity=0.18");
	else if (color == "cine")
		add("eq=contrast=1.08:saturation=0.94:gamma=0.98,colorbalance=rs=0.03:gs=0.0:bs=-0.04:rh=-0.02:bh=0.03");
	else if (color == "natural")
		add("eq=contrast=1.02:saturation=1.04");
	if (sharpen > 0.01) { // «Mejorar calidad»: nitidez adaptativa (CAS) que no crea halos
		if (mst_has_filter(t, work, "cas"))
			add("cas=strength=" + mst_fmt(std::min(1.0, sharpen * (upscale ? 0.8 : 0.6))));
		else
			add("unsharp=5:5:" + mst_fmt(sharpen * (upscale ? 0.9 : 0.6)) + ":3:3:0.0");
		decisions.push_back(upscale ? "reescalado a " + std::to_string(short_out) + "p con detalle" : "nitidez adaptativa");
	}
	if (upscale || color != "ninguno")
		add("deband=1thr=0.015:2thr=0.015:3thr=0.015:range=12:blur=1");
	if (fps_out > 0)
		add("fps=" + mst_fmt(fps_out));
	add("format=yuv420p");

	// ---- codificador (de mejor a más compatible)
	bool hevc = codec == "hevc";
	std::string cq_hw = quality == "maximo" ? (hevc ? "18" : "17") : quality == "alto" ? (hevc ? "21" : "19") : (hevc ? "24" : "22");
	std::string crf = quality == "maximo" ? (hevc ? "18" : "16") : quality == "alto" ? (hevc ? "21" : "18") : (hevc ? "24" : "21");
	std::string pre_hw = quality == "rapido" ? "p4" : "p7";
	std::string pre_sw = quality == "maximo" ? "slow" : quality == "alto" ? "medium" : "faster";
	// tope de bitrate generoso para que el archivo no se dispare en escenas muy movidas
	int px = ow * oh;
	int maxk = px >= 3840 * 2160 * 0.9 ? 90000 : px >= 2560 * 1440 * 0.9 ? 50000 : px >= 1920 * 1080 * 0.9 ? 30000 : 16000;
	std::string mx = std::to_string(maxk) + "k", bs = std::to_string(maxk * 2) + "k";
	std::vector<std::vector<std::string>> encs;
	if (hevc)
		encs = {{"-c:v", "hevc_nvenc", "-preset", pre_hw, "-tune", "hq", "-rc", "vbr", "-cq", cq_hw, "-b:v", "0", "-maxrate", mx, "-bufsize", bs,
			 "-multipass", "fullres", "-spatial-aq", "1", "-temporal-aq", "1", "-rc-lookahead", "32", "-bf", "4", "-tag:v", "hvc1"},
			{"-c:v", "hevc_amf", "-quality", "quality", "-rc", "qvbr", "-qvbr_quality_level", cq_hw, "-maxrate", mx, "-tag:v", "hvc1"},
			{"-c:v", "hevc_qsv", "-preset", "veryslow", "-global_quality", cq_hw, "-maxrate", mx, "-tag:v", "hvc1"},
			{"-c:v", "libx265", "-preset", pre_sw, "-crf", crf, "-x265-params", "aq-mode=3:psy-rd=2.0:vbv-maxrate=" + std::to_string(maxk) +
			 ":vbv-bufsize=" + std::to_string(maxk * 2), "-tag:v", "hvc1"}};
	else
		encs = {{"-c:v", "h264_nvenc", "-preset", pre_hw, "-tune", "hq", "-rc", "vbr", "-cq", cq_hw, "-b:v", "0", "-maxrate", mx, "-bufsize", bs,
			 "-multipass", "fullres", "-spatial-aq", "1", "-temporal-aq", "1", "-rc-lookahead", "32", "-profile:v", "high"},
			{"-c:v", "h264_amf", "-quality", "quality", "-rc", "qvbr", "-qvbr_quality_level", cq_hw, "-maxrate", mx},
			{"-c:v", "h264_qsv", "-preset", "veryslow", "-global_quality", cq_hw, "-maxrate", mx},
			{"-c:v", "libx264", "-preset", pre_sw, "-crf", crf, "-maxrate", mx, "-bufsize", bs, "-profile:v", "high", "-aq-mode", "3"}};

	// nombre de salida: nunca sobrescribe
	std::string stem = path_utf8(in.stem()) + "_PRO";
	fs::path target = outdir / aivc::from_utf8(stem + ".mp4");
	for (int n = 2; fs::exists(target, ec); n++)
		target = outdir / aivc::from_utf8(stem + " (" + std::to_string(n) + ").mp4");
	fs::path part = target;
	part += ".part.mp4";

	double fr = fps_out > 0 ? fps_out : 30;
	int gop = std::max(1, (int)std::lround(fr / 2));
	fs::path prog = status;
	if (!prog.empty())
		prog += ".ffprog";
	bool done = false;
	std::string used;
	auto t0 = std::chrono::steady_clock::now();
	for (auto &enc : encs) {
		mst_status(status, {{"phase", "video"}, {"duration", len}, {"encoder", enc[1]}, {"decisions", decisions}, {"width", ow}, {"height", oh}, {"input", path_utf8(in)}});
		std::vector<std::string> args = {"-y", "-hide_banner", "-loglevel", "error"};
		if (!prog.empty())
			args.insert(args.end(), {"-progress", path_utf8(prog), "-stats_period", "1"});
		args.insert(args.end(), trim.begin(), trim.end());
		args.insert(args.end(), {"-i", path_utf8(in)});
		args.insert(args.end(), to.begin(), to.end());
		args.insert(args.end(), {"-map", "0:v:0", "-vf", vf});
		args.insert(args.end(), enc.begin(), enc.end());
		args.insert(args.end(), {"-g", std::to_string(gop), "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709"});
		if (has_audio)
			args.insert(args.end(), {"-map", "0:a:0", "-af", achain, "-c:a", "aac", "-b:a", "320k", "-ar", "48000"});
		args.insert(args.end(), {"-movflags", "+faststart", path_utf8(part)});
		int rc = run(t.ffmpeg, args, work, work / ("ffmpeg_" + enc[1] + ".log"));
		if (rc == 0 && fs::exists(part, ec) && fs::file_size(part, ec) > 1000) {
			done = true;
			used = enc[1];
			break;
		}
		logln("Codificador " + enc[1] + " no disponible o falló (código " + std::to_string(rc) + "); se prueba el siguiente");
		fs::remove(part, ec);
	}
	double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	if (!done) {
		mst_status(status, {{"phase", "error"}, {"error", "ningún codificador funcionó; ver " + path_utf8(work / "master.log")}});
		return 5;
	}
	fs::rename(part, target, ec);
	if (ec) {
		fs::copy_file(part, target, ec);
		fs::remove(part, ec);
	}
	json info = probe_file_info(t, target, work);
	info["path"] = path_utf8(target);
	info["encoder"] = used;
	info["seconds"] = std::round(secs * 10) / 10;
	info["speed"] = secs > 0 ? std::round(len / secs * 100) / 100 : 0;
	info["phase"] = "listo";
	info["duration_in"] = len;
	info["decisions"] = decisions;
	mst_status(status, info);
	logln("Render PRO listo con " + used + " en " + mst_fmt(secs) + " s (" + mst_fmt(len / std::max(0.01, secs)) + "x): " + path_utf8(target));
	std::cout << path_utf8(target) << "\n";
	g_log.close();
	if (!p.value("keep_temp", false))
		fs::remove_all(work, ec);
	return 0;
}
