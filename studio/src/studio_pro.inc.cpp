/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// Incluido por studio.cpp — Render PRO bajo demanda y Control de espacio (limpieza de vídeos).
//
// Render PRO: el creador elige una grabación o un clip, un preajuste y la carpeta de salida. Nunca es automático.
// Espacio:    muestra cuánto ocupa cada tipo de vídeo y permite borrar (a la Papelera o definitivamente), a mano o con
//             una limpieza automática opcional (desactivada por defecto). Nunca toca archivos que se estén escribiendo.

static const std::set<std::string> PRO_VIDEO_EXT = {".mp4", ".mkv", ".mov", ".flv", ".ts", ".m4v", ".webm", ".avi"};

static bool pro_is_video(const fs::path &p)
{
	std::string e = p.extension().string();
	std::transform(e.begin(), e.end(), e.begin(), ::tolower);
	return PRO_VIDEO_EXT.count(e) > 0;
}

static std::string pro_rec_dir()
{
	json o = obs_status();
	return o.value("rec_dir", "");
}

static fs::path pro_render_dir()
{
	json s = load_settings();
	std::string d = s.value("render", json::object()).value("outdir", "");
	return d.empty() ? g_clips_root.parent_path() / "Render PRO" : fs::u8path(d);
}

// ---------------------------------------------------------------- categorías de espacio
struct ProCat {
	std::string id, label;
	fs::path dir;
	bool recursive;
};

static std::vector<ProCat> pro_categories()
{
	std::vector<ProCat> v;
	v.push_back({"buffer", "Búfer de clips (temporales)", g_clips_root / "raw", false});
	v.push_back({"clips", "Clips creados (carpeta de cada clip)", g_clips_root, true});
	v.push_back({"exports", "Clips exportados", exports_dir(), true});
	std::string rd = pro_rec_dir();
	if (!rd.empty())
		v.push_back({"recordings", "Grabaciones de OBS", fs::u8path(rd), false});
	v.push_back({"renders", "Render PRO", pro_render_dir(), false});
	return v;
}

struct ProFile {
	fs::path p;
	uintmax_t bytes;
	int64_t mtime; // segundos unix
};

static int64_t pro_mtime(const fs::path &p)
{
	std::error_code ec;
	auto ft = fs::last_write_time(p, ec);
	if (ec)
		return 0;
	auto sys = std::chrono::time_point_cast<std::chrono::seconds>(ft - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
	return (int64_t)sys.time_since_epoch().count();
}

// vídeos de una categoría. «clips» no entra en raw/ ni en la carpeta de exportados (tienen su propia categoría).
static std::vector<ProFile> pro_files(const ProCat &c)
{
	std::vector<ProFile> out;
	std::error_code ec;
	if (!fs::is_directory(c.dir, ec))
		return out;
	fs::path ex = fs::weakly_canonical(exports_dir(), ec), raw = fs::weakly_canonical(g_clips_root / "raw", ec);
	auto take = [&](const fs::path &p) {
		if (!pro_is_video(p) || p.filename().string().find(".part.") != std::string::npos)
			return;
		out.push_back({p, fs::file_size(p, ec), pro_mtime(p)});
	};
	if (c.id == "clips") { // un clip = su carpeta entera (máster, vídeos, meta.json): la biblioteca queda coherente
		for (auto &d : fs::directory_iterator(c.dir, fs::directory_options::skip_permission_denied, ec)) {
			if (!d.is_directory(ec) || !fs::exists(d.path() / "meta.json", ec))
				continue;
			fs::path cp = fs::weakly_canonical(d.path(), ec);
			if (cp == ex || cp == raw)
				continue;
			uintmax_t b = 0;
			int64_t mt = 0;
			for (auto it = fs::recursive_directory_iterator(d.path(), fs::directory_options::skip_permission_denied, ec);
			     it != fs::recursive_directory_iterator(); it.increment(ec)) {
				if (ec)
					break;
				if (it->is_regular_file(ec)) {
					b += fs::file_size(it->path(), ec);
					mt = std::max(mt, pro_mtime(it->path()));
				}
			}
			out.push_back({d.path(), b, mt});
		}
		return out;
	}
	if (!c.recursive) {
		for (auto &e : fs::directory_iterator(c.dir, fs::directory_options::skip_permission_denied, ec))
			if (e.is_regular_file(ec))
				take(e.path());
		return out;
	}
	for (auto it = fs::recursive_directory_iterator(c.dir, fs::directory_options::skip_permission_denied, ec);
	     it != fs::recursive_directory_iterator(); it.increment(ec)) {
		if (ec)
			break;
		if (it->is_directory(ec)) {
			fs::path cp = fs::weakly_canonical(it->path(), ec);
			if (c.id == "clips" && (cp == ex || cp == raw)) {
				it.disable_recursion_pending();
				continue;
			}
			if (it.depth() >= 3)
				it.disable_recursion_pending();
			continue;
		}
		if (it->is_regular_file(ec))
			take(it->path());
	}
	return out;
}

static json pro_usage()
{
	json cats = json::array();
	uintmax_t total = 0;
	for (auto &c : pro_categories()) {
		auto fsv = pro_files(c);
		uintmax_t b = 0;
		int64_t oldest = 0;
		for (auto &f : fsv) {
			b += f.bytes;
			if (!oldest || (f.mtime && f.mtime < oldest))
				oldest = f.mtime;
		}
		total += b;
		cats.push_back({{"id", c.id}, {"label", c.label}, {"dir", u8(c.dir)}, {"files", fsv.size()}, {"bytes", (double)b}, {"oldest", oldest}});
	}
	std::error_code ec;
	fs::space_info si = fs::space(g_clips_root.parent_path(), ec);
	return {{"categories", cats},
		{"total_bytes", (double)total},
		{"disk_free", ec ? 0.0 : (double)si.available},
		{"disk_total", ec ? 0.0 : (double)si.capacity},
		{"rec_dir_known", !pro_rec_dir().empty()}};
}

// a la Papelera (recuperable) o definitivo; nunca un archivo modificado hace menos de 3 min (se está escribiendo)
static bool pro_delete(const fs::path &p, int64_t mtime, bool permanent, std::string &err)
{
	if (std::time(nullptr) - mtime < 180) {
		err = "en uso o recién escrito";
		return false;
	}
	std::error_code ec;
#ifdef _WIN32
	if (!permanent) {
		std::wstring w = p.wstring();
		w.push_back(L'\0'); // doble terminador
		SHFILEOPSTRUCTW op{};
		op.wFunc = FO_DELETE;
		op.pFrom = w.c_str();
		op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
		int rc = SHFileOperationW(&op);
		if (rc != 0 || op.fAnyOperationsAborted) {
			err = "Windows no pudo moverlo a la Papelera (código " + std::to_string(rc) + ")";
			return false;
		}
		return true;
	}
#else
	if (!permanent) { // fuera de Windows: carpeta «Papelera AIVC» junto a la biblioteca
		fs::path bin = g_clips_root.parent_path() / "Papelera AIVC";
		fs::create_directories(bin, ec);
		fs::path dst = bin / p.filename();
		for (int n = 2; fs::exists(dst, ec); n++)
			dst = bin / (p.stem().string() + " (" + std::to_string(n) + ")" + p.extension().string());
		fs::rename(p, dst, ec);
		if (ec) {
			err = ec.message();
			return false;
		}
		return true;
	}
#endif
	fs::remove_all(p, ec);
	if (ec) {
		err = ec.message();
		return false;
	}
	return true;
}

// limpieza: categorías elegidas; older_days>0 → solo más antiguos; max_gb>0 → borra los más antiguos hasta quedar por debajo
static json pro_clean(const std::vector<std::string> &ids, double older_days, double max_gb, bool permanent, bool dry, const std::string &why)
{
	std::vector<ProFile> cand;
	std::set<std::string> want(ids.begin(), ids.end());
	for (auto &c : pro_categories())
		if (want.count(c.id))
			for (auto &f : pro_files(c))
				cand.push_back(f);
	std::sort(cand.begin(), cand.end(), [](const ProFile &a, const ProFile &b) { return a.mtime < b.mtime; });
	int64_t now = std::time(nullptr);
	uintmax_t total = 0;
	for (auto &f : cand)
		total += f.bytes;
	double limit = max_gb > 0 ? max_gb * 1024.0 * 1024.0 * 1024.0 : 0;
	std::vector<ProFile> pick;
	uintmax_t keep = total;
	for (auto &f : cand) {
		bool old = older_days > 0 && now - f.mtime > older_days * 86400.0;
		bool over = limit > 0 && keep > limit;
		bool all = older_days <= 0 && limit <= 0;
		if (all || old || over) {
			pick.push_back(f);
			keep -= f.bytes;
		}
	}
	json done = json::array(), failed = json::array();
	uintmax_t freed = 0;
	for (auto &f : pick) {
		std::string err;
		if (dry || pro_delete(f.p, f.mtime, permanent, err)) {
			freed += f.bytes;
			if (done.size() < 200)
				done.push_back({{"path", u8(f.p)}, {"bytes", (double)f.bytes}});
		} else if (failed.size() < 50)
			failed.push_back({{"path", u8(f.p)}, {"error", err}});
	}
	if (!dry)
		logln("Limpieza (" + why + "): " + std::to_string(done.size()) + " vídeo(s), " + std::to_string(freed / (1024 * 1024)) + " MB " +
		      (permanent ? "borrados definitivamente" : "a la Papelera") + (failed.empty() ? "" : ", " + std::to_string(failed.size()) + " omitidos"));
	return {{"ok", true},	 {"dry_run", dry},	  {"count", pick.size()},	   {"deleted", done},
		{"failed", failed}, {"freed_bytes", (double)freed}, {"permanent", permanent}, {"candidates_bytes", (double)total}};
}

// limpieza automática (opcional, desactivada por defecto): al arrancar y cada hora
static json pro_cleanup_cfg()
{
	json d = {{"auto", false}, {"categories", {"buffer"}}, {"older_days", 14}, {"max_gb", 0}, {"permanent", false}, {"last_run", 0}, {"last_result", ""}};
	json s = load_settings().value("cleanup", json::object());
	for (auto &[k, v] : s.items())
		d[k] = v;
	return d;
}

static void pro_cleanup_auto_loop()
{
	std::this_thread::sleep_for(std::chrono::seconds(90)); // deja arrancar OBS y el búfer
	for (;;) {
		json c = pro_cleanup_cfg();
		if (c.value("auto", false)) {
			obs_status(); // nada que hacer si no hay datos: pro_rec_dir() vacío deja fuera las grabaciones
			std::vector<std::string> ids;
			for (auto &x : c["categories"])
				if (x.is_string())
					ids.push_back(x);
			double od = c.value("older_days", 14.0), mg = c.value("max_gb", 0.0);
			if (!ids.empty() && (od > 0 || mg > 0)) { // la automática nunca borra «todo» sin un criterio
				json r = pro_clean(ids, od, mg, c.value("permanent", false), false, "automática");
				json s = load_settings();
				s["cleanup"] = c;
				s["cleanup"]["last_run"] = (int64_t)std::time(nullptr);
				s["cleanup"]["last_result"] = std::to_string(r.value("count", 0)) + " vídeo(s), " +
							     std::to_string((long long)(r.value("freed_bytes", 0.0) / 1048576.0)) + " MB";
				save_settings(s);
			}
		}
		std::this_thread::sleep_for(std::chrono::hours(1));
	}
}

// ---------------------------------------------------------------- Render PRO
static fs::path pick_folder_dialog(const wchar_t *title)
{
#ifdef _WIN32
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	BROWSEINFOW bi{};
	bi.lpszTitle = title;
	bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
	bi.hwndOwner = GetForegroundWindow();
	PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
	fs::path out;
	if (pidl) {
		wchar_t buf[MAX_PATH * 2];
		if (SHGetPathFromIDListW(pidl, buf))
			out = fs::path(buf);
		CoTaskMemFree(pidl);
	}
	CoUninitialize();
	return out;
#else
	(void)title;
	return {};
#endif
}

static json pro_sources()
{
	json recs = json::array(), clips = json::array();
	std::vector<ProFile> r, c;
	for (auto &cat : pro_categories()) {
		if (cat.id == "recordings")
			r = pro_files(cat);
		else if (cat.id == "exports")
			c = pro_files(cat);
	}
	auto sorter = [](const ProFile &a, const ProFile &b) { return a.mtime > b.mtime; };
	std::sort(r.begin(), r.end(), sorter);
	std::sort(c.begin(), c.end(), sorter);
	for (size_t i = 0; i < r.size() && i < 40; i++)
		recs.push_back({{"path", u8(r[i].p)}, {"name", u8(r[i].p.filename())}, {"bytes", (double)r[i].bytes}, {"mtime", r[i].mtime}});
	for (size_t i = 0; i < c.size() && i < 40; i++)
		clips.push_back({{"path", u8(c[i].p)}, {"name", u8(c[i].p.filename())}, {"bytes", (double)c[i].bytes}, {"mtime", c[i].mtime}});
	return {{"recordings", recs}, {"clips", clips}, {"rec_dir", pro_rec_dir()}, {"outdir", u8(pro_render_dir())}};
}

// progreso del ffmpeg (-progress) → trabajo del panel
static void pro_watch(const std::string &job, const fs::path &status, std::atomic<bool> *stop)
{
	while (!stop->load()) {
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		try {
			json st = json::parse(read_file(status));
			std::string ph = st.value("phase", "");
			double dur = st.value("duration", 0.0);
			if (ph == "analisis")
				set_job(job, "analizando la imagen", 0.01, "luz, color y ruido (8 fotogramas)");
			else if (ph == "audio")
				set_job(job, "midiendo el audio", 0.03, "limpieza de voz y sonoridad a -14 LUFS (2 pasadas)");
			else if (ph == "video") {
				std::string pr = read_file(fs::path(status.string() + ".ffprog"));
				size_t k = pr.rfind("out_time_us=");
				double us = k == std::string::npos ? 0 : std::atof(pr.c_str() + k + 12);
				size_t ks = pr.rfind("speed=");
				std::string speed = ks == std::string::npos ? "" : pr.substr(ks + 6, pr.find('\n', ks) - ks - 6);
				double frac = dur > 0 ? std::min(0.99, us / 1e6 / dur) : 0;
				set_job(job, "renderizando", 0.05 + 0.94 * frac,
					st.value("encoder", "") + " · " + std::to_string(st.value("width", 0)) + "x" + std::to_string(st.value("height", 0)) +
						(speed.empty() ? "" : " · " + speed));
			}
		} catch (...) {
		}
	}
}

static std::string pro_start_render(const std::string &in, const fs::path &od, const json &preset)
{
	std::string job = add_job("render", "Render PRO · " + u8(fs::u8path(in).filename()));
	fs::path status = g_data_dir / ("render_" + job + ".json");
	fs::path pf = g_data_dir / ("render_" + job + "_preset.json");
	write_file_atomic(pf, preset.dump());
	std::thread([=]() {
		std::error_code e2;
		fs::remove(status, e2);
		std::atomic<bool> stop{false};
		std::thread w(pro_watch, job, status, &stop);
		int rc = run_engine({"--master", in, "--out", u8(od), "--preset", u8(pf), "--status", u8(status)}, g_data_dir / ("render_" + job + ".log"));
		stop = true;
		w.join();
		json st;
		try {
			st = json::parse(read_file(status));
		} catch (...) {
		}
		if (rc == 0 && st.value("phase", "") == "listo") {
			char d[600];
			snprintf(d, sizeof(d), "%s · %.0f MB · %.1f min de render (%.2fx) · %s", st.value("encoder", "").c_str(),
				 st.value("bytes", 0.0) / 1048576.0, st.value("seconds", 0.0) / 60.0, st.value("speed", 0.0),
				 st.value("path", "").c_str());
			std::string ds;
			for (auto &x : st.value("decisions", json::array()))
				if (x.is_string())
					ds += (ds.empty() ? "" : ", ") + x.get<std::string>();
			set_job(job, "listo", 1, ds.empty() ? std::string(d) : ds + " · " + d);
		} else
			set_job(job, "error", 1, st.value("error", "ver " + u8(g_data_dir / ("render_" + job + ".log"))));
		fs::remove(pf, e2);
		fs::remove(fs::path(status.string() + ".ffprog"), e2);
	}).detach();
	return job;
}


// ---------------------------------------------------------------- aviso al terminar de grabar
static json pro_render_settings()
{
	json r = load_settings().value("render", json::object());
	if (!r.contains("ask_after_record"))
		r["ask_after_record"] = true;
	return r;
}

static void pro_ask_render(std::string file)
{
#ifdef _WIN32
	std::error_code ec;
	fs::path fp = fs::u8path(file);
	double mb = (double)fs::file_size(fp, ec) / 1048576.0;
	fs::path od = pro_render_dir();
	char size[64];
	snprintf(size, sizeof(size), "%.0f MB", mb);
	std::string msg = "Terminaste de grabar «" + u8(fp.filename()) + "» (" + size + ").\n\n¿Quieres renderizarlo con Render PRO?\n" +
			  "Voz limpia, volumen estándar de redes, luz, color y nitidez ajustados solo lo necesario. El original no se toca.\n\n" +
			  "Se guardará en: " + u8(od) + "\n\n(Puedes desactivar este aviso en el panel, en Render PRO.)";
	int r = MessageBoxW(nullptr, fs::u8path(msg).wstring().c_str(), L"PRO para OBS Studio — Render PRO",
			    MB_YESNO | MB_ICONQUESTION | MB_TOPMOST | MB_SETFOREGROUND);
	if (r != IDYES) {
		logln("Render PRO: el creador dijo que no a «" + u8(fp.filename()) + "»");
		return;
	}
	json preset = pro_render_settings().value("preset", json::object());
	fs::create_directories(od, ec);
	pro_start_render(file, od, preset);
	std::string url = "http://127.0.0.1:" + std::to_string(g_port) + "/#render";
	std::wstring w(url.begin(), url.end());
	ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
	logln("Render PRO: grabación nueva " + file + " (el aviso solo existe en Windows)");
#endif
}

static void pro_record_watch()
{
	std::string last;
	bool init = false;
	for (;;) {
		std::this_thread::sleep_for(std::chrono::seconds(2));
		json o = obs_status();
		std::string cur = o.value("last_recording", "");
		if (!init) {
			last = cur; // no preguntar por grabaciones de antes de abrir el panel
			init = !o.empty();
			continue;
		}
		if (cur.empty() || cur == last)
			continue;
		last = cur;
		std::error_code ec;
		if (!fs::exists(fs::u8path(cur), ec) || fs::file_size(fs::u8path(cur), ec) < 1024 * 1024)
			continue;
		if (pro_render_settings().value("ask_after_record", true))
			std::thread(pro_ask_render, cur).detach();
	}
}

static void pro_routes(httplib::Server &srv)
{
	static std::once_flag once;
	std::call_once(once, [] {
		std::thread(pro_cleanup_auto_loop).detach();
		std::thread(pro_record_watch).detach();
	});

	srv.Get("/api/render/sources", [](const httplib::Request &, httplib::Response &res) {
		json j = pro_sources();
		j["settings"] = pro_render_settings();
		json_reply(res, j);
	});
	srv.Post("/api/render/settings", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req), st = load_settings();
		if (b.contains("ask_after_record"))
			st["render"]["ask_after_record"] = b.value("ask_after_record", true);
		if (b.contains("preset") && b["preset"].is_object())
			st["render"]["preset"] = b["preset"];
		save_settings(st);
		json_reply(res, {{"ok", true}, {"settings", pro_render_settings()}});
	});
	srv.Post("/api/render/pick-file", [](const httplib::Request &, httplib::Response &res) { json_reply(res, {{"path", pick_video_file()}}); });
	srv.Post("/api/render/pick-folder", [](const httplib::Request &, httplib::Response &res) {
		fs::path p = pick_folder_dialog(L"PRO para OBS Studio — ¿Dónde guardar el Render PRO?");
		if (!p.empty()) {
			json s = load_settings();
			s["render"]["outdir"] = u8(p);
			save_settings(s);
		}
		json_reply(res, {{"path", u8(p)}});
	});
	srv.Post("/api/render/start", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		std::string in = b.value("input", "");
		if (in.empty() || !fs::exists(fs::u8path(in)))
			return json_reply(res, {{"error", "elige un vídeo que exista"}}, 400);
		fs::path od = b.value("outdir", "").empty() ? pro_render_dir() : fs::u8path(b.value("outdir", ""));
		std::error_code ec;
		fs::create_directories(od, ec);
		if (!fs::is_directory(od, ec))
			return json_reply(res, {{"error", "no se puede usar la carpeta de salida"}}, 400);
		json preset = b.value("preset", json::object());
		{
			json st = load_settings();
			st["render"]["preset"] = preset; // el último preajuste se usa también en el aviso al terminar de grabar
			save_settings(st);
		}
		std::string job = pro_start_render(in, od, preset);
		json_reply(res, {{"ok", true}, {"job", job}, {"outdir", u8(od)}});
	});
	srv.Post("/api/render/reveal", [](const httplib::Request &req, httplib::Response &res) {
		std::string p = body_json(req).value("path", "");
		std::error_code ec;
		if (p.empty() || !fs::exists(fs::u8path(p), ec))
			return json_reply(res, {{"error", "no existe"}}, 404);
		open_in_shell(fs::u8path(p), !fs::is_directory(fs::u8path(p), ec));
		json_reply(res, {{"ok", true}});
	});

	// ---- acerca de y soporte: solo abre direcciones conocidas (nunca una URL que llegue del navegador)
	srv.Post("/api/about/open", [](const httplib::Request &req, httplib::Response &res) {
		static const std::map<std::string, std::string> L = {
			{"github", "https://github.com/unicode247423/OBS-FULL-"},
			{"issues", "https://github.com/unicode247423/OBS-FULL-/issues/new"},
			{"releases", "https://github.com/unicode247423/OBS-FULL-/releases"},
			{"license", "https://github.com/unicode247423/OBS-FULL-/blob/main/LICENSE"},
			{"paypal", "https://www.paypal.com/myaccount/transfer/homepage/pay"},
			{"mail", "mailto:numero2474@gmail.com?subject=PRO%20para%20OBS%20Studio"}};
		std::string what = body_json(req).value("what", "");
		if (what == "logs") {
			open_in_shell(g_data_dir, false);
			return json_reply(res, {{"ok", true}});
		}
		auto it = L.find(what);
		if (it == L.end())
			return json_reply(res, {{"error", "enlace desconocido"}}, 400);
#ifdef _WIN32
		std::wstring w(it->second.begin(), it->second.end());
		ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
		json_reply(res, {{"ok", true}, {"url", it->second}});
	});

	// ---- lienzo vertical (el plugin lo dibuja y escribe su estado; aquí solo se reenvían órdenes)
	srv.Get("/api/vcanvas/state", [](const httplib::Request &, httplib::Response &res) {
		// el plugin reescribe el archivo cada segundo: si justo se está renombrando, se reintenta
		json st = json::object();
		for (int i = 0; i < 3; i++) {
			try {
				st = json::parse(read_file(g_data_dir / "vcanvas_state.json"));
				break;
			} catch (...) {
				std::this_thread::sleep_for(std::chrono::milliseconds(60));
			}
		}
		std::error_code ec;
		auto age = pro_mtime(g_data_dir / "vcanvas_state.json");
		int64_t now = std::time(nullptr);
		st["obs"] = !st.empty() && (now - st.value("time", (int64_t)0) < 10 || (age && now - age < 10)); // OBS abierto
		json_reply(res, st);
	});
	srv.Get("/api/vcanvas/preview.jpg", [](const httplib::Request &, httplib::Response &res) {
		std::string img = read_file(g_data_dir / "vcanvas_preview.jpg");
		if (img.empty()) {
			res.status = 404;
			return;
		}
		res.set_header("Cache-Control", "no-store");
		res.set_content(img, "image/jpeg");
	});
	// vídeo continuo (MJPEG) para el panel acoplado: el plugin escribe ~15 fps mientras alguien lo mira
	srv.Get("/api/vcanvas/stream.mjpg", [](const httplib::Request &, httplib::Response &res) {
		res.set_header("Cache-Control", "no-store");
		auto last = std::make_shared<int64_t>(0);
		auto ping = std::make_shared<int64_t>(0);
		auto t0 = std::make_shared<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
		res.set_chunked_content_provider("multipart/x-mixed-replace; boundary=aivcframe", [last, ping, t0](size_t, httplib::DataSink &sink) {
			int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
			if (now - *t0 > 30 * 60 * 1000) // 30 min por conexión; el panel se reconecta solo
				return false;
			if (now - *ping > 2500) { // pedirle al plugin que siga generando la vista previa
				*ping = now;
				std::string err;
				studio_cmd({{"type", "vcanvas"}, {"text", "vc_preview"}}, err);
			}
			fs::path f = g_data_dir / "vcanvas_preview.jpg";
			std::error_code ec;
			auto ft = fs::last_write_time(f, ec);
			int64_t stamp = ec ? 0 : (int64_t)ft.time_since_epoch().count();
			if (stamp && stamp != *last) {
				std::string img = read_file(f);
				if (img.size() > 100 && img[0] == (char)0xFF && img[1] == (char)0xD8) {
					*last = stamp;
					std::string head = "--aivcframe\r\nContent-Type: image/jpeg\r\nContent-Length: " + std::to_string(img.size()) + "\r\n\r\n";
					if (!sink.write(head.data(), head.size()) || !sink.write(img.data(), img.size()) || !sink.write("\r\n", 2))
						return false;
				}
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(40));
			return sink.is_writable();
		});
	});
	srv.Post("/api/vcanvas/cmd", [](const httplib::Request &req, httplib::Response &res) {
		std::string text = body_json(req).value("text", ""), err;
		if (text.rfind("vc_", 0) != 0 || text.size() > 1000)
			return json_reply(res, {{"error", "orden no válida"}}, 400);
		if (!studio_cmd({{"type", "vcanvas"}, {"text", text}}, err))
			return json_reply(res, {{"error", err}}, 409);
		json_reply(res, {{"ok", true}});
	});
	srv.Post("/api/vcanvas/key", [](const httplib::Request &req, httplib::Response &res) {
		// la clave de transmisión vertical se guarda cifrada (DPAPI); nunca se devuelve ni se registra
		std::string key = body_json(req).value("key", "");
		fs::path f = g_data_dir / "vcanvas_stream.bin";
		std::error_code ec;
		if (key.empty()) {
			fs::remove(f, ec);
			return json_reply(res, {{"ok", true}, {"has_key", false}});
		}
		std::string blob = protect_data(key);
		std::fill(key.begin(), key.end(), '\0');
		if (blob.empty() || !write_file_atomic(f, blob))
			return json_reply(res, {{"error", "no se pudo guardar la clave"}}, 500);
		json_reply(res, {{"ok", true}, {"has_key", true}});
	});

	// ---- espacio
	srv.Get("/api/space/usage", [](const httplib::Request &, httplib::Response &res) {
		json u = pro_usage();
		u["cleanup"] = pro_cleanup_cfg();
		json_reply(res, u);
	});
	srv.Post("/api/space/clean", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		std::vector<std::string> ids;
		for (auto &x : b.value("categories", json::array()))
			if (x.is_string())
				ids.push_back(x);
		if (ids.empty())
			return json_reply(res, {{"error", "elige qué borrar"}}, 400);
		bool dry = b.value("dry_run", true); // por defecto solo calcula; borrar exige dry_run=false y confirm=true
		if (!dry && !b.value("confirm", false))
			return json_reply(res, {{"error", "falta la confirmación"}}, 400);
		json_reply(res, pro_clean(ids, b.value("older_days", 0.0), b.value("max_gb", 0.0), b.value("permanent", false), dry, "manual"));
	});
	srv.Post("/api/space/auto", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req), c = pro_cleanup_cfg();
		for (const char *k : {"auto", "categories", "older_days", "max_gb", "permanent"})
			if (b.contains(k))
				c[k] = b[k];
		c["older_days"] = std::max(0.0, std::min(3650.0, c.value("older_days", 14.0)));
		c["max_gb"] = std::max(0.0, std::min(100000.0, c.value("max_gb", 0.0)));
		if (c.value("auto", false) && c.value("older_days", 0.0) <= 0 && c.value("max_gb", 0.0) <= 0)
			return json_reply(res, {{"error", "la limpieza automática necesita una antigüedad o un límite de GB"}}, 400);
		json s = load_settings();
		s["cleanup"] = c;
		save_settings(s);
		logln(std::string("Limpieza automática ") + (c.value("auto", false) ? "activada" : "desactivada"));
		json_reply(res, {{"ok", true}, {"cleanup", c}});
	});
	srv.Post("/api/space/open", [](const httplib::Request &req, httplib::Response &res) {
		std::string id = body_json(req).value("id", "");
		for (auto &c : pro_categories())
			if (c.id == id) {
				std::error_code ec;
				fs::create_directories(c.dir, ec);
				open_in_shell(c.dir, false);
				return json_reply(res, {{"ok", true}});
			}
		json_reply(res, {{"error", "no existe"}}, 404);
	});
}
