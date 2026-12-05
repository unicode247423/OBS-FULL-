// AI Viral Clips Studio — Panel del Creador (servidor local en 127.0.0.1).
// Sirve la interfaz web (carpeta web/ junto al ejecutable), la biblioteca de clips, los vídeos,
// lanza el motor para importar y volver a producir, conecta cuentas (OAuth oficial) y publica.
// Licencia del proyecto: ver LICENSE. cpp-httplib (MIT), nlohmann/json (MIT).

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#endif

#include "httplib.h"
#include "net.hpp"
#include "publish.hpp"

namespace fs = std::filesystem;

static const char *STUDIO_VERSION = "0.2.0";
static int g_port = 17860;
static fs::path g_clips_root; // carpeta de clips (contiene clips/, raw/)
static fs::path g_engine;
static fs::path g_data_dir;   // %LOCALAPPDATA%/AIViralClips
static fs::path g_web;
static std::mutex g_mx;       // protege meta.json, settings y tokens
static std::ofstream g_log;

static std::string u8(const fs::path &p)
{
	auto s = p.u8string();
	return std::string(s.begin(), s.end());
}

static std::string now_str()
{
	std::time_t t = std::time(nullptr);
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &t);
#else
	localtime_r(&t, &tm);
#endif
	char b[32];
	std::strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &tm);
	return b;
}

static void logln(const std::string &s)
{
	std::string line = "[" + now_str() + "] " + s;
	std::cerr << line << "\n";
	if (g_log.is_open())
		g_log << line << "\n" << std::flush;
}

static std::string read_file(const fs::path &p)
{
	std::ifstream f(p, std::ios::binary);
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

static bool write_file_atomic(const fs::path &p, const std::string &data)
{
	fs::path tmp = p;
	tmp += ".tmp";
	{
		std::ofstream f(tmp, std::ios::binary);
		if (!f)
			return false;
		f << data;
	}
	std::error_code ec;
	fs::rename(tmp, p, ec);
	if (ec) {
		fs::remove(p, ec);
		fs::rename(tmp, p, ec);
	}
	return !ec;
}

static fs::path exe_dir()
{
#ifdef _WIN32
	wchar_t buf[MAX_PATH * 4];
	DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
	return fs::path(std::wstring(buf, n)).parent_path();
#else
	return fs::canonical("/proc/self/exe").parent_path();
#endif
}

// ---------------------------------------------------------------------------
// Ajustes y credenciales
// ---------------------------------------------------------------------------

static json load_settings()
{
	json s = json::object();
	try {
		s = json::parse(read_file(g_data_dir / "studio.json"));
	} catch (...) {
	}
	// valores por defecto
	if (!s.contains("app"))
		s["app"] = json::object();
	if (!s.contains("defaults"))
		s["defaults"] = {{"category", "gaming"}, {"lang", "auto"}, {"formats", "9x16"}};
	return s;
}

static void save_settings(const json &s)
{
	fs::create_directories(g_data_dir);
	write_file_atomic(g_data_dir / "studio.json", s.dump(2));
}

// Credenciales de las apps: primero las incluidas en el producto (apps.json junto al exe), luego las del usuario
static json app_config()
{
	json base = json::object();
	try {
		base = json::parse(read_file(exe_dir() / "apps.json"));
	} catch (...) {
	}
	json user = load_settings()["app"];
	for (auto &[k, v] : user.items()) {
		if (!v.is_object())
			continue;
		for (auto &[kk, vv] : v.items())
			if (vv.is_string() && !vv.get<std::string>().empty())
				base[k][kk] = vv;
	}
	return base;
}

static json load_tokens()
{
	std::string blob = read_file(g_data_dir / "tokens.dat");
	if (blob.empty())
		return json::object();
	try {
		return json::parse(unprotect_data(blob));
	} catch (...) {
		return json::object();
	}
}

static void save_tokens(const json &t)
{
	fs::create_directories(g_data_dir);
	write_file_atomic(g_data_dir / "tokens.dat", protect_data(t.dump()));
}

// ---------------------------------------------------------------------------
// Biblioteca
// ---------------------------------------------------------------------------

static fs::path clip_dir_for(const std::string &id)
{
	fs::path base = g_clips_root / "clips";
	std::error_code ec;
	if (!fs::exists(base, ec))
		return {};
	for (auto &e : fs::directory_iterator(base, ec)) {
		if (!e.is_directory())
			continue;
		std::string name = u8(e.path().filename());
		if (name.rfind(id + "_", 0) == 0 || name == id)
			if (fs::exists(e.path() / "meta.json"))
				return e.path();
	}
	return {};
}

static json read_meta(const fs::path &dir)
{
	try {
		return json::parse(read_file(dir / "meta.json"));
	} catch (...) {
		return json();
	}
}

struct Job {
	std::string id, kind, label, status = "en cola", detail;
	double progress = 0;
	std::string started;
};
static std::deque<Job> g_jobs;
static std::atomic<int> g_job_seq{0};

static std::string add_job(const std::string &kind, const std::string &label)
{
	std::lock_guard<std::mutex> lk(g_mx);
	Job j;
	j.id = std::to_string(++g_job_seq);
	j.kind = kind;
	j.label = label;
	j.started = now_str();
	g_jobs.push_front(j);
	while (g_jobs.size() > 40)
		g_jobs.pop_back();
	return j.id;
}

static void set_job(const std::string &id, const std::string &status, double progress, const std::string &detail = "")
{
	std::lock_guard<std::mutex> lk(g_mx);
	for (auto &j : g_jobs)
		if (j.id == id) {
			j.status = status;
			j.progress = progress;
			if (!detail.empty())
				j.detail = detail;
		}
}

static json list_clips()
{
	json arr = json::array();
	fs::path base = g_clips_root / "clips";
	std::error_code ec;
	if (!fs::exists(base, ec))
		return arr;
	for (auto &e : fs::directory_iterator(base, ec)) {
		if (!e.is_directory())
			continue;
		std::string name = u8(e.path().filename());
		if (name.empty() || name[0] == '_' || name.find("_tmp") != std::string::npos)
			continue;
		json m = read_meta(e.path());
		if (!m.is_object())
			continue;
		m["folder"] = name;
		if (!m.contains("status"))
			m["status"] = "listo";
		std::error_code e2;
		auto thumb = e.path() / "thumb.jpg";
		m["thumb_v"] = fs::exists(thumb, e2) ? (long long)fs::last_write_time(thumb, e2).time_since_epoch().count() % 1000000007LL : 0;
		arr.push_back(m);
	}
	std::sort(arr.begin(), arr.end(), [](const json &a, const json &b) { return a.value("id", "") > b.value("id", ""); });
	return arr;
}

// ---------------------------------------------------------------------------
// Procesos
// ---------------------------------------------------------------------------

static int run_engine(const std::vector<std::string> &args, const fs::path &log_file)
{
	std::string cmd = "\"" + u8(g_engine) + "\"";
	for (auto &a : args) {
		std::string q = "\"";
		for (char c : a)
			q += c == '"' ? std::string("\\\"") : std::string(1, c);
		cmd += " " + q + "\"";
	}
#ifdef _WIN32
	int wl = MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, nullptr, 0);
	std::wstring w(wl, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, w.data(), wl);
	SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
	HANDLE h = CreateFileW(log_file.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, nullptr);
	STARTUPINFOW si{};
	si.cb = sizeof(si);
	if (h != INVALID_HANDLE_VALUE) {
		si.dwFlags = STARTF_USESTDHANDLES;
		si.hStdOutput = si.hStdError = h;
	}
	PROCESS_INFORMATION pi{};
	BOOL ok = CreateProcessW(nullptr, w.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
				 nullptr, nullptr, &si, &pi);
	if (h != INVALID_HANDLE_VALUE)
		CloseHandle(h);
	if (!ok)
		return -1;
	WaitForSingleObject(pi.hProcess, INFINITE);
	DWORD code = 1;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return (int)code;
#else
	int rc = std::system((cmd + " > \"" + u8(log_file) + "\" 2>&1").c_str());
	return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
#endif
}

static void open_in_shell(const fs::path &p, bool select)
{
#ifdef _WIN32
	if (select) {
		std::wstring args = L"/select,\"" + p.wstring() + L"\"";
		ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
	} else
		ShellExecuteW(nullptr, L"open", p.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
	(void)select;
	std::system(("xdg-open \"" + u8(p) + "\" &").c_str());
#endif
}

static std::string pick_video_file()
{
#ifdef _WIN32
	wchar_t file[4096] = L"";
	OPENFILENAMEW of{};
	of.lStructSize = sizeof(of);
	of.lpstrFilter = L"Vídeos\0*.mp4;*.mkv;*.mov;*.flv;*.webm;*.ts;*.m4v\0Todos los archivos\0*.*\0";
	of.lpstrFile = file;
	of.nMaxFile = 4096;
	of.lpstrTitle = L"AI Viral Clips — Importar vídeo";
	of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
	HWND fg = GetForegroundWindow();
	of.hwndOwner = fg;
	if (!GetOpenFileNameW(&of))
		return "";
	return u8(fs::path(file));
#else
	return "";
#endif
}

// ---------------------------------------------------------------------------
// Servir archivos con soporte de Range (vídeos)
// ---------------------------------------------------------------------------

static std::string mime_for(const fs::path &p)
{
	std::string e = u8(p.extension());
	std::transform(e.begin(), e.end(), e.begin(), ::tolower);
	if (e == ".mp4" || e == ".m4v")
		return "video/mp4";
	if (e == ".mkv")
		return "video/x-matroska";
	if (e == ".webm")
		return "video/webm";
	if (e == ".mov")
		return "video/quicktime";
	if (e == ".jpg" || e == ".jpeg")
		return "image/jpeg";
	if (e == ".png")
		return "image/png";
	if (e == ".json")
		return "application/json";
	if (e == ".html")
		return "text/html; charset=utf-8";
	if (e == ".js")
		return "application/javascript; charset=utf-8";
	if (e == ".css")
		return "text/css; charset=utf-8";
	if (e == ".svg")
		return "image/svg+xml";
	if (e == ".ass" || e == ".txt" || e == ".log")
		return "text/plain; charset=utf-8";
	return "application/octet-stream";
}

static void serve_file(const fs::path &p, httplib::Response &res)
{
	std::error_code ec;
	if (!fs::exists(p, ec) || fs::is_directory(p, ec)) {
		res.status = 404;
		return;
	}
	uint64_t size = fs::file_size(p, ec);
	auto path = std::make_shared<fs::path>(p);
	res.set_header("Cache-Control", "no-cache");
	res.set_content_provider((size_t)size, mime_for(p),
				 [path](size_t offset, size_t length, httplib::DataSink &sink) {
					 std::ifstream f(*path, std::ios::binary);
					 if (!f)
						 return false;
					 f.seekg((std::streamoff)offset);
					 std::vector<char> buf(256 * 1024);
					 size_t left = length;
					 while (left > 0 && f) {
						 size_t n = std::min(left, buf.size());
						 f.read(buf.data(), (std::streamsize)n);
						 size_t got = (size_t)f.gcount();
						 if (got == 0)
							 break;
						 if (!sink.write(buf.data(), got))
							 return false;
						 left -= got;
					 }
					 return true;
				 });
}

static bool safe_name(const std::string &s)
{
	return !s.empty() && s.find("..") == std::string::npos && s.find('/') == std::string::npos &&
	       s.find('\\') == std::string::npos && s.find(':') == std::string::npos;
}

// ---------------------------------------------------------------------------
// OAuth (PKCE + estado por plataforma)
// ---------------------------------------------------------------------------

struct Pending {
	std::string verifier, state;
};
static std::map<std::string, Pending> g_oauth;

static std::string redirect_uri(const std::string &p)
{
	std::string host = p == "youtube" ? "127.0.0.1" : "localhost";
	return "http://" + host + ":" + std::to_string(g_port) + "/oauth/" + p + "/callback";
}

static const char *PLATFORM_OF[][2] = {{"youtube", "youtube"}, {"tiktok", "tiktok"}, {"facebook", "meta"}, {"instagram", "meta"}};

static std::string account_key(const std::string &platform)
{
	for (auto &p : PLATFORM_OF)
		if (platform == p[0])
			return p[1];
	return platform;
}

static json accounts_status()
{
	json app = app_config(), tok;
	{
		std::lock_guard<std::mutex> lk(g_mx);
		tok = load_tokens();
	}
	auto has = [&](const char *k, std::initializer_list<const char *> fields) {
		auto c = app.value(k, json::object());
		for (auto f : fields)
			if (c.value(f, "").empty())
				return false;
		return true;
	};
	json out = json::object();
	out["youtube"] = {{"configured", has("youtube", {"client_id", "client_secret"})},
			  {"connected", tok.contains("youtube")},
			  {"account", tok.value("youtube", json::object()).value("account", "")},
			  {"redirect", redirect_uri("youtube")}};
	out["tiktok"] = {{"configured", has("tiktok", {"client_key", "client_secret"})},
			 {"connected", tok.contains("tiktok")},
			 {"account", tok.value("tiktok", json::object()).value("account", "")},
			 {"redirect", redirect_uri("tiktok")}};
	json m = tok.value("meta", json::object());
	json pages = json::array();
	for (auto &p : m.value("pages", json::array()))
		pages.push_back({{"id", p.value("id", "")}, {"name", p.value("name", "")},
				 {"ig", p.contains("ig") ? p["ig"].value("username", "") : ""}});
	out["meta"] = {{"configured", has("meta", {"app_id", "app_secret"})},
		       {"connected", tok.contains("meta")},
		       {"account", m.value("account", "")},
		       {"pages", pages},
		       {"selected_page", m.value("selected_page", "")},
		       {"redirect", redirect_uri("meta")}};
	return out;
}

// ---------------------------------------------------------------------------
// Publicación en segundo plano
// ---------------------------------------------------------------------------

static void update_publish(const fs::path &dir, const std::string &platform, const json &st)
{
	std::lock_guard<std::mutex> lk(g_mx);
	json m = read_meta(dir);
	if (!m.is_object())
		return;
	if (!m.contains("publish") || !m["publish"].is_object())
		m["publish"] = json::object();
	json cur = m["publish"].value(platform, json::object());
	for (auto &[k, v] : st.items())
		cur[k] = v;
	m["publish"][platform] = cur;
	write_file_atomic(dir / "meta.json", m.dump(2));
}

static void publish_thread(fs::path dir, std::string platform, std::string file, std::string title, std::string desc,
			   std::string privacy, std::string job)
{
	update_publish(dir, platform, {{"status", "subiendo"}, {"progress", 0.0}, {"error", ""}, {"at", now_str()}});
	set_job(job, "subiendo", 0);
	json tokens, app = app_config();
	{
		std::lock_guard<std::mutex> lk(g_mx);
		tokens = load_tokens();
	}
	PublishRequest rq{platform, file, title, desc, privacy};
	double lastp = -1;
	auto res = publish_video(rq, tokens, app, [&](double p) {
		if (p - lastp >= 0.05 || p >= 1.0) {
			lastp = p;
			update_publish(dir, platform, {{"progress", p}});
			set_job(job, "subiendo", p);
		}
	});
	{
		std::lock_guard<std::mutex> lk(g_mx);
		json cur = load_tokens(); // conservar renovaciones de token
		for (auto &[k, v] : tokens.items())
			cur[k] = v;
		save_tokens(cur);
	}
	if (res.ok) {
		update_publish(dir, platform, {{"status", "publicado"}, {"progress", 1.0}, {"id", res.id}, {"url", res.url},
					       {"note", res.note}, {"at", now_str()}});
		set_job(job, "publicado", 1, res.note);
		logln("Publicado en " + platform + ": " + res.url + " " + res.note);
	} else {
		update_publish(dir, platform, {{"status", "error"}, {"error", res.error}, {"at", now_str()}});
		set_job(job, "error", 0, res.error);
		logln("Error al publicar en " + platform + ": " + res.error);
	}
}

// ---------------------------------------------------------------------------
// Servidor
// ---------------------------------------------------------------------------

static void json_reply(httplib::Response &res, const json &j, int status = 200)
{
	res.status = status;
	res.set_header("Cache-Control", "no-store");
	res.set_content(j.dump(), "application/json; charset=utf-8");
}

static json body_json(const httplib::Request &req)
{
	try {
		return json::parse(req.body);
	} catch (...) {
		return json::object();
	}
}

static std::string page_msg(const std::string &title, const std::string &msg, bool ok)
{
	return "<!DOCTYPE html><html><head><meta charset='utf-8'><title>AI Viral Clips</title><style>body{font-family:Segoe UI,"
	       "system-ui;background:#0b0d12;color:#e9ecf2;display:grid;place-items:center;height:100vh;margin:0}"
	       ".c{background:#151924;padding:32px 40px;border-radius:16px;max-width:520px;text-align:center}"
	       "h1{font-size:22px;color:" +
	       std::string(ok ? "#3ddc97" : "#ff6b6b") + "}</style></head><body><div class='c'><h1>" + title + "</h1><p>" + msg +
	       "</p><p>Ya puedes cerrar esta pestaña y volver al Panel del Creador.</p></div>"
	       "<script>setTimeout(()=>{try{window.close()}catch(e){}},2500)</script></body></html>";
}

int studio_main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
		if (a == "--clips")
			g_clips_root = fs::u8path(next());
		else if (a == "--engine")
			g_engine = fs::u8path(next());
		else if (a == "--port")
			g_port = std::atoi(next().c_str());
		else if (a == "--version") {
			std::cout << STUDIO_VERSION << "\n";
			return 0;
		}
	}
#ifdef _WIN32
	wchar_t *la = nullptr;
	if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &la))) {
		g_data_dir = fs::path(la) / L"AIViralClips";
		CoTaskMemFree(la);
	}
#else
	g_data_dir = fs::path(getenv("HOME") ? getenv("HOME") : "/tmp") / ".aiviralclips";
#endif
	fs::create_directories(g_data_dir);
	g_log.open(g_data_dir / "studio.log", std::ios::app);
	json st = load_settings();
	if (g_clips_root.empty())
		g_clips_root = fs::u8path(st.value("clips_root", ""));
	if (g_clips_root.empty())
		g_clips_root = g_data_dir / "clips";
	fs::create_directories(g_clips_root / "clips");
	if (g_engine.empty()) {
		g_engine = exe_dir() / "aivc-engine.exe";
		if (!fs::exists(g_engine))
			g_engine = exe_dir() / "aivc-engine";
	}
	st["clips_root"] = u8(g_clips_root);
	save_settings(st);
	g_web = exe_dir() / "web";
	logln(std::string("AI Viral Clips Studio ") + STUDIO_VERSION + " · clips: " + u8(g_clips_root) + " · motor: " + u8(g_engine));

	httplib::Server srv;
	srv.set_payload_max_length(4 * 1024 * 1024);
	srv.new_task_queue = [] { return new httplib::ThreadPool(8); };

	// interfaz
	srv.Get("/", [](const httplib::Request &, httplib::Response &res) { serve_file(g_web / "index.html", res); });
	srv.Get(R"(/web/([A-Za-z0-9_.\-]+))", [](const httplib::Request &req, httplib::Response &res) {
		std::string n = req.matches[1];
		if (!safe_name(n)) {
			res.status = 400;
			return;
		}
		serve_file(g_web / n, res);
	});

	// reproductor oficial de YouTube incrustado (para la fuente de navegador de OBS)
	srv.Get("/player", [](const httplib::Request &, httplib::Response &res) { serve_file(g_web / "player.html", res); });

	// archivos de clips
	srv.Get(R"(/media/([^/]+)/([^/]+))", [](const httplib::Request &req, httplib::Response &res) {
		std::string folder = req.matches[1], file = req.matches[2];
		if (!safe_name(folder) || !safe_name(file)) {
			res.status = 400;
			return;
		}
		serve_file(g_clips_root / "clips" / fs::u8path(folder) / fs::u8path(file), res);
	});
	srv.Get(R"(/source/([A-Za-z0-9\-]+))", [](const httplib::Request &req, httplib::Response &res) {
		fs::path d = clip_dir_for(req.matches[1]);
		json m = d.empty() ? json() : read_meta(d);
		if (!m.is_object()) {
			res.status = 404;
			return;
		}
		serve_file(fs::u8path(m.value("source_clip", "")), res);
	});

	// API
	srv.Get("/api/status", [](const httplib::Request &, httplib::Response &res) {
		json jobs = json::array();
		{
			std::lock_guard<std::mutex> lk(g_mx);
			for (auto &j : g_jobs)
				jobs.push_back({{"id", j.id}, {"kind", j.kind}, {"label", j.label}, {"status", j.status},
						{"progress", j.progress}, {"detail", j.detail}, {"started", j.started}});
		}
		json_reply(res, {{"version", STUDIO_VERSION},
				 {"clips_root", u8(g_clips_root)},
				 {"engine", u8(g_engine)},
				 {"engine_found", fs::exists(g_engine)},
				 {"jobs", jobs},
				 {"defaults", load_settings()["defaults"]}});
	});
	srv.Get("/api/clips", [](const httplib::Request &, httplib::Response &res) { json_reply(res, list_clips()); });

	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/meta)", [](const httplib::Request &req, httplib::Response &res) {
		fs::path d = clip_dir_for(req.matches[1]);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json b = body_json(req);
		std::lock_guard<std::mutex> lk(g_mx);
		json m = read_meta(d);
		for (auto k : {"title", "description", "hashtags"})
			if (b.contains(k) && b[k].is_string())
				m[k] = b[k];
		write_file_atomic(d / "meta.json", m.dump(2));
		json_reply(res, {{"ok", true}});
	});

	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/edit)", [](const httplib::Request &req, httplib::Response &res) {
		std::string id = req.matches[1];
		fs::path d = clip_dir_for(id);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json b = body_json(req);
		{
			std::lock_guard<std::mutex> lk(g_mx);
			json m = read_meta(d);
			if (m.value("status", "") == "procesando")
				return json_reply(res, {{"error", "el clip ya se está procesando"}}, 409);
			json ed = m.value("edit", json::object());
			if (b.contains("edit") && b["edit"].is_object())
				for (auto &[k, v] : b["edit"].items())
					ed[k] = v;
			m["edit"] = ed;
			if (b.contains("formats") && b["formats"].is_array() && b["formats"].size())
				m["formats"] = b["formats"];
			for (auto k : {"title", "description", "hashtags"})
				if (b.contains(k) && b[k].is_string())
					m[k] = b[k];
			m["status"] = "procesando";
			write_file_atomic(d / "meta.json", m.dump(2));
		}
		std::string job = add_job("render", "Volver a producir " + id);
		std::thread([d, job]() {
			set_job(job, "procesando", 0.1);
			int rc = run_engine({"--rerender", u8(d)}, d / "rerender.log");
			set_job(job, rc == 0 ? "listo" : "error", 1, rc == 0 ? "" : "ver engine.log");
		}).detach();
		json_reply(res, {{"ok", true}, {"job", job}});
	});

	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/delete)", [](const httplib::Request &req, httplib::Response &res) {
		fs::path d = clip_dir_for(req.matches[1]);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		fs::path trash = g_clips_root / "clips" / "_papelera";
		fs::create_directories(trash);
		std::error_code ec;
		fs::rename(d, trash / d.filename(), ec);
		json_reply(res, {{"ok", !ec}, {"error", ec ? ec.message() : ""}});
	});

	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/open)", [](const httplib::Request &req, httplib::Response &res) {
		fs::path d = clip_dir_for(req.matches[1]);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json m = read_meta(d);
		fs::path f = m.contains("outputs") && m["outputs"].size() ? d / fs::u8path(m["outputs"][0].get<std::string>()) : d;
		open_in_shell(f, true);
		json_reply(res, {{"ok", true}});
	});

	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/publish)", [](const httplib::Request &req, httplib::Response &res) {
		std::string id = req.matches[1];
		fs::path d = clip_dir_for(id);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json b = body_json(req), m = read_meta(d);
		json acc = accounts_status();
		json started = json::array(), errors = json::array();
		for (auto &pj : b.value("platforms", json::array())) {
			std::string p = pj.get<std::string>();
			std::string ak = account_key(p);
			if (!acc.contains(ak) || !acc[ak].value("connected", false)) {
				errors.push_back(p + ": cuenta no conectada");
				continue;
			}
			std::string fmt = p == "youtube" || p == "tiktok" || p == "instagram" || p == "facebook" ? "9x16" : "9x16";
			std::string file;
			for (auto &o : m.value("outputs", json::array()))
				if (o.get<std::string>().find(fmt) != std::string::npos)
					file = u8(d / fs::u8path(o.get<std::string>()));
			if (file.empty() && m.value("outputs", json::array()).size())
				file = u8(d / fs::u8path(m["outputs"][0].get<std::string>()));
			if (file.empty()) {
				errors.push_back(p + ": el clip no tiene vídeo");
				continue;
			}
			std::string title = b.value("title", m.value("title", ""));
			std::string desc = b.value("description", m.value("description", ""));
			std::string privacy = b.value("privacy", "public");
			std::string job = add_job("publish", p + " · " + title);
			std::thread(publish_thread, d, p, file, title, desc, privacy, job).detach();
			started.push_back(p);
		}
		json_reply(res, {{"started", started}, {"errors", errors}});
	});

	srv.Post("/api/import", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		std::string path = b.value("path", "");
		if (path.empty())
			path = pick_video_file();
		if (path.empty())
			return json_reply(res, {{"cancelled", true}});
		if (!fs::exists(fs::u8path(path)))
			return json_reply(res, {{"error", "el archivo no existe"}}, 400);
		json def = load_settings()["defaults"];
		std::string cat = b.value("category", def.value("category", "gaming"));
		std::string lang = b.value("lang", def.value("lang", "auto"));
		std::string formats = b.value("formats", def.value("formats", "9x16"));
		int max_clips = b.value("max_clips", 5);
		std::string label = u8(fs::u8path(path).filename());
		std::string job = add_job("import", "Importar " + label);
		std::thread([=]() {
			set_job(job, "analizando", 0.1, "transcripción, momentos, rostros y render");
			fs::path log = g_data_dir / ("import_" + job + ".log");
			std::vector<std::string> args = {"--input", path, "--outdir", u8(g_clips_root), "--formats", formats,
							 "--category", cat, "--lang", lang, "--trigger", "import",
							 "--max-clips", std::to_string(max_clips)};
			if (b.contains("edit"))
				args.insert(args.end(), {"--edit", b["edit"].dump()});
			int rc = run_engine(args, log);
			set_job(job, rc == 0 ? "listo" : "error", 1, rc == 0 ? "" : "ver " + u8(log));
		}).detach();
		json_reply(res, {{"ok", true}, {"job", job}, {"file", label}});
	});

	srv.Post("/api/open-library", [](const httplib::Request &, httplib::Response &res) {
		open_in_shell(g_clips_root / "clips", false);
		json_reply(res, {{"ok", true}});
	});

	srv.Get("/api/settings", [](const httplib::Request &, httplib::Response &res) {
		json s = load_settings();
		// no devolver secretos completos
		json app = s["app"];
		for (auto &[k, v] : app.items())
			if (v.is_object())
				for (auto &[kk, vv] : v.items())
					if (kk.find("secret") != std::string::npos && vv.is_string() && !vv.get<std::string>().empty())
						vv = "••••••••";
		s["app"] = app;
		s["builtin_apps"] = fs::exists(exe_dir() / "apps.json");
		json_reply(res, s);
	});
	srv.Post("/api/settings", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		std::lock_guard<std::mutex> lk(g_mx);
		json s = load_settings();
		if (b.contains("defaults") && b["defaults"].is_object())
			for (auto &[k, v] : b["defaults"].items())
				s["defaults"][k] = v;
		if (b.contains("app") && b["app"].is_object())
			for (auto &[k, v] : b["app"].items())
				if (v.is_object())
					for (auto &[kk, vv] : v.items())
						if (vv.is_string() && vv.get<std::string>() != "••••••••")
							s["app"][k][kk] = vv;
		save_settings(s);
		json_reply(res, {{"ok", true}});
	});

	srv.Get("/api/accounts", [](const httplib::Request &, httplib::Response &res) { json_reply(res, accounts_status()); });
	srv.Post(R"(/api/accounts/(youtube|tiktok|meta)/disconnect)", [](const httplib::Request &req, httplib::Response &res) {
		std::lock_guard<std::mutex> lk(g_mx);
		json t = load_tokens();
		t.erase(req.matches[1].str());
		save_tokens(t);
		json_reply(res, {{"ok", true}});
	});
	srv.Post("/api/accounts/meta/page", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		std::lock_guard<std::mutex> lk(g_mx);
		json t = load_tokens();
		if (t.contains("meta"))
			t["meta"]["selected_page"] = b.value("page", "");
		save_tokens(t);
		json_reply(res, {{"ok", true}});
	});

	srv.Get(R"(/oauth/(youtube|tiktok|meta)/start)", [](const httplib::Request &req, httplib::Response &res) {
		std::string p = req.matches[1];
		json app = app_config();
		Pending pd;
		pd.verifier = base64url(random_token(48));
		pd.state = base64url(random_token(18));
		std::string challenge = base64url(sha256_bin(pd.verifier));
		std::string url = oauth_start_url(p, app, redirect_uri(p), pd.state, challenge);
		{
			std::lock_guard<std::mutex> lk(g_mx);
			g_oauth[p] = pd;
		}
		res.set_redirect(url);
	});
	srv.Get(R"(/oauth/(youtube|tiktok|meta)/callback/?)", [](const httplib::Request &req, httplib::Response &res) {
		std::string p = req.matches[1];
		Pending pd;
		{
			std::lock_guard<std::mutex> lk(g_mx);
			pd = g_oauth[p];
			g_oauth.erase(p);
		}
		if (req.has_param("error")) {
			res.set_content(page_msg("Conexión cancelada", req.get_param_value("error_description").empty()
									    ? req.get_param_value("error")
									    : req.get_param_value("error_description"),
						 false),
					"text/html; charset=utf-8");
			return;
		}
		if (pd.state.empty() || req.get_param_value("state") != pd.state) {
			res.set_content(page_msg("Error de seguridad", "El estado de la conexión no coincide. Vuelve a intentarlo.", false),
					"text/html; charset=utf-8");
			return;
		}
		json tokens;
		{
			std::lock_guard<std::mutex> lk(g_mx);
			tokens = load_tokens();
		}
		std::string err = oauth_finish(p, req.get_param_value("code"), redirect_uri(p), pd.verifier, app_config(), tokens);
		{
			std::lock_guard<std::mutex> lk(g_mx);
			if (tokens.contains(p))
				save_tokens(tokens);
		}
		logln("OAuth " + p + ": " + (err.empty() ? "conectado" : err));
		res.set_content(err.empty() ? page_msg("¡Cuenta conectada!", "La conexión con " + p + " está lista.", true)
					    : page_msg("No se pudo conectar", err, false),
				"text/html; charset=utf-8");
	});

	// solo escucha en el equipo local
	if (!srv.bind_to_port("127.0.0.1", g_port)) {
		logln("El puerto " + std::to_string(g_port) + " está ocupado (¿el panel ya está abierto?)");
		return 3;
	}
	logln("Panel del Creador en http://127.0.0.1:" + std::to_string(g_port) + "/");
	srv.listen_after_bind();
	return 0;
}

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	int argc = 0;
	wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
	std::vector<std::string> args;
	std::vector<char *> argv;
	for (int i = 0; i < argc; i++) {
		int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
		std::string s(n > 0 ? n - 1 : 0, '\0');
		WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s.data(), n, nullptr, nullptr);
		args.push_back(s);
	}
	for (auto &s : args)
		argv.push_back(s.data());
	LocalFree(wargv);
	return studio_main((int)argv.size(), argv.data());
}
#else
int main(int argc, char **argv)
{
	return studio_main(argc, argv);
}
#endif
