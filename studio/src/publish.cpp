/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — publicación con APIs oficiales.
// Referencias (comprobadas el 2026-12-05):
//   YouTube:  OAuth 2.0 para apps de escritorio (loopback) + videos.insert con subida reanudable.
//             Proyectos sin auditoría: los vídeos quedan privados.
//   TikTok:   Login Kit for Desktop (redirect http://localhost:PUERTO, PKCE S256) + Content Posting API
//             (creator_info → video/init FILE_UPLOAD → PUT por trozos). Sin auditoría: solo privado.
//   Meta:     Facebook Login + Graph API v26.0. Facebook: /{page}/video_reels (start → rupload → finish).
//             Instagram: /{ig-user}/media REELS upload_type=resumable → rupload → media_publish.
#include "publish.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <thread>

#include "net.hpp"

namespace fs = std::filesystem;

static long long now_s()
{
	return (long long)std::time(nullptr);
}

static json parse_or_empty(const std::string &s)
{
	try {
		return json::parse(s);
	} catch (...) {
		return json::object();
	}
}

static std::string api_error(const HttpResponse &r)
{
	if (!r.error.empty())
		return r.error;
	json j = parse_or_empty(r.body);
	std::string msg;
	if (j.contains("error")) {
		auto &e = j["error"];
		if (e.is_object())
			msg = e.value("message", "") + (e.contains("code") && e["code"].is_string() ? " (" + e["code"].get<std::string>() + ")" : "");
		else if (e.is_string())
			msg = e.get<std::string>() + " " + j.value("error_description", "");
	}
	if (msg.empty())
		msg = r.body.substr(0, 300);
	return "HTTP " + std::to_string(r.status) + ": " + msg;
}

static bool read_range(const std::string &file, uint64_t off, uint64_t len, std::string &out)
{
	std::ifstream f(fs::u8path(file), std::ios::binary);
	if (!f)
		return false;
	f.seekg((std::streamoff)off);
	out.resize((size_t)len);
	f.read(out.data(), (std::streamsize)len);
	return (uint64_t)f.gcount() == len;
}

static std::string graph_ver(const json &app)
{
	return app.value("meta", json::object()).value("graph_version", "v26.0");
}

// ---------------------------------------------------------------------------
// OAuth
// ---------------------------------------------------------------------------

std::string oauth_start_url(const std::string &p, const json &app, const std::string &redirect, const std::string &state,
			    const std::string &challenge)
{
	if (p == "youtube") {
		auto c = app.value("youtube", json::object());
		return "https://accounts.google.com/o/oauth2/v2/auth?" +
		       form_encode({{"client_id", c.value("client_id", "")},
				    {"redirect_uri", redirect},
				    {"response_type", "code"},
				    {"scope", "https://www.googleapis.com/auth/youtube.upload https://www.googleapis.com/auth/youtube.readonly"},
				    {"access_type", "offline"},
				    {"prompt", "consent"},
				    {"state", state},
				    {"code_challenge", challenge},
				    {"code_challenge_method", "S256"}});
	}
	if (p == "tiktok") {
		auto c = app.value("tiktok", json::object());
		return "https://www.tiktok.com/v2/auth/authorize/?" +
		       form_encode({{"client_key", c.value("client_key", "")},
				    {"response_type", "code"},
				    {"scope", "user.info.basic,video.publish,video.upload"},
				    {"redirect_uri", redirect},
				    {"state", state},
				    {"code_challenge", challenge},
				    {"code_challenge_method", "S256"}});
	}
	if (p == "meta") {
		auto c = app.value("meta", json::object());
		return "https://www.facebook.com/" + graph_ver(app) + "/dialog/oauth?" +
		       form_encode({{"client_id", c.value("app_id", "")},
				    {"redirect_uri", redirect},
				    {"state", state},
				    {"response_type", "code"},
				    {"scope", "pages_show_list,pages_read_engagement,pages_manage_posts,publish_video,"
					      "business_management,instagram_basic,instagram_content_publish"}});
	}
	return "";
}

std::string oauth_finish(const std::string &p, const std::string &code, const std::string &redirect,
			 const std::string &verifier, const json &app, json &tokens)
{
	if (p == "youtube") {
		auto c = app.value("youtube", json::object());
		auto r = http_request("POST", "https://oauth2.googleapis.com/token",
				      {{"Content-Type", "application/x-www-form-urlencoded"}},
				      form_encode({{"code", code},
						   {"client_id", c.value("client_id", "")},
						   {"client_secret", c.value("client_secret", "")},
						   {"redirect_uri", redirect},
						   {"grant_type", "authorization_code"},
						   {"code_verifier", verifier}}));
		if (r.status != 200)
			return api_error(r);
		json j = parse_or_empty(r.body);
		json t = {{"access_token", j.value("access_token", "")},
			  {"refresh_token", j.value("refresh_token", "")},
			  {"expires_at", now_s() + j.value("expires_in", 3600) - 60}};
		auto me = http_request("GET", "https://www.googleapis.com/youtube/v3/channels?part=snippet&mine=true",
				       {{"Authorization", "Bearer " + t["access_token"].get<std::string>()}}, "");
		json mj = parse_or_empty(me.body);
		if (mj.contains("items") && mj["items"].size())
			t["account"] = mj["items"][0]["snippet"].value("title", "");
		tokens["youtube"] = t;
		return "";
	}
	if (p == "tiktok") {
		auto c = app.value("tiktok", json::object());
		auto r = http_request("POST", "https://open.tiktokapis.com/v2/oauth/token/",
				      {{"Content-Type", "application/x-www-form-urlencoded"}},
				      form_encode({{"client_key", c.value("client_key", "")},
						   {"client_secret", c.value("client_secret", "")},
						   {"code", code},
						   {"grant_type", "authorization_code"},
						   {"redirect_uri", redirect},
						   {"code_verifier", verifier}}));
		json j = parse_or_empty(r.body);
		if (r.status != 200 || !j.contains("access_token"))
			return api_error(r);
		json t = {{"access_token", j.value("access_token", "")},
			  {"refresh_token", j.value("refresh_token", "")},
			  {"open_id", j.value("open_id", "")},
			  {"expires_at", now_s() + j.value("expires_in", 86400) - 60},
			  {"refresh_expires_at", now_s() + j.value("refresh_expires_in", 0)}};
		auto me = http_request("GET", "https://open.tiktokapis.com/v2/user/info/?fields=display_name",
				       {{"Authorization", "Bearer " + t["access_token"].get<std::string>()}}, "");
		json mj = parse_or_empty(me.body);
		if (mj.contains("data") && mj["data"].contains("user"))
			t["account"] = mj["data"]["user"].value("display_name", "");
		tokens["tiktok"] = t;
		return "";
	}
	if (p == "meta") {
		auto c = app.value("meta", json::object());
		std::string gv = graph_ver(app);
		auto r = http_request("GET", "https://graph.facebook.com/" + gv + "/oauth/access_token?" +
						     form_encode({{"client_id", c.value("app_id", "")},
								  {"redirect_uri", redirect},
								  {"client_secret", c.value("app_secret", "")},
								  {"code", code}}),
				      {}, "");
		json j = parse_or_empty(r.body);
		if (r.status != 200 || !j.contains("access_token"))
			return api_error(r);
		std::string short_tok = j["access_token"];
		// token de larga duración (~60 días)
		auto r2 = http_request("GET", "https://graph.facebook.com/" + gv + "/oauth/access_token?" +
						      form_encode({{"grant_type", "fb_exchange_token"},
								   {"client_id", c.value("app_id", "")},
								   {"client_secret", c.value("app_secret", "")},
								   {"fb_exchange_token", short_tok}}),
				       {}, "");
		json j2 = parse_or_empty(r2.body);
		std::string user_tok = j2.value("access_token", short_tok);
		json t = {{"user_token", user_tok}, {"expires_at", now_s() + j2.value("expires_in", 3600 * 24 * 60)}};
		auto pr = http_request("GET", "https://graph.facebook.com/" + gv +
						      "/me/accounts?fields=id,name,access_token,instagram_business_account{id,username}"
						      "&access_token=" + url_encode(user_tok),
				       {}, "");
		json pj = parse_or_empty(pr.body);
		json pages = json::array();
		if (pj.contains("data"))
			for (auto &pg : pj["data"]) {
				json e = {{"id", pg.value("id", "")}, {"name", pg.value("name", "")},
					  {"token", pg.value("access_token", "")}};
				if (pg.contains("instagram_business_account"))
					e["ig"] = {{"id", pg["instagram_business_account"].value("id", "")},
						   {"username", pg["instagram_business_account"].value("username", "")}};
				pages.push_back(e);
			}
		t["pages"] = pages;
		t["selected_page"] = pages.size() ? pages[0].value("id", "") : "";
		auto me = http_request("GET", "https://graph.facebook.com/" + gv + "/me?fields=name&access_token=" + url_encode(user_tok), {}, "");
		t["account"] = parse_or_empty(me.body).value("name", "");
		tokens["meta"] = t;
		if (pages.empty())
			return "Conectado, pero la cuenta no administra ninguna página de Facebook";
		return "";
	}
	return "plataforma desconocida";
}

static std::string ensure_youtube_token(json &tokens, const json &app)
{
	auto &t = tokens["youtube"];
	if (t.value("expires_at", 0LL) > now_s() + 30)
		return t.value("access_token", "");
	auto c = app.value("youtube", json::object());
	auto r = http_request("POST", "https://oauth2.googleapis.com/token", {{"Content-Type", "application/x-www-form-urlencoded"}},
			      form_encode({{"client_id", c.value("client_id", "")},
					   {"client_secret", c.value("client_secret", "")},
					   {"refresh_token", t.value("refresh_token", "")},
					   {"grant_type", "refresh_token"}}));
	json j = parse_or_empty(r.body);
	if (r.status != 200 || !j.contains("access_token"))
		return "";
	t["access_token"] = j["access_token"];
	t["expires_at"] = now_s() + j.value("expires_in", 3600) - 60;
	return t["access_token"];
}

static std::string ensure_tiktok_token(json &tokens, const json &app)
{
	auto &t = tokens["tiktok"];
	if (t.value("expires_at", 0LL) > now_s() + 30)
		return t.value("access_token", "");
	auto c = app.value("tiktok", json::object());
	auto r = http_request("POST", "https://open.tiktokapis.com/v2/oauth/token/",
			      {{"Content-Type", "application/x-www-form-urlencoded"}},
			      form_encode({{"client_key", c.value("client_key", "")},
					   {"client_secret", c.value("client_secret", "")},
					   {"grant_type", "refresh_token"},
					   {"refresh_token", t.value("refresh_token", "")}}));
	json j = parse_or_empty(r.body);
	if (r.status != 200 || !j.contains("access_token"))
		return "";
	t["access_token"] = j["access_token"];
	t["refresh_token"] = j.value("refresh_token", t.value("refresh_token", ""));
	t["expires_at"] = now_s() + j.value("expires_in", 86400) - 60;
	return t["access_token"];
}

// ---------------------------------------------------------------------------
// Subidas
// ---------------------------------------------------------------------------

static PublishResult up_youtube(const PublishRequest &rq, json &tokens, const json &app, ProgressFn prog)
{
	PublishResult res;
	std::string tok = ensure_youtube_token(tokens, app);
	if (tok.empty()) {
		res.error = "La sesión de YouTube caducó: vuelve a conectar la cuenta";
		return res;
	}
	uint64_t size = fs::file_size(fs::u8path(rq.file));
	std::string title = rq.title.substr(0, 100);
	std::string desc = rq.description;
	if (desc.find("#Shorts") == std::string::npos && desc.find("#shorts") == std::string::npos)
		desc += " #Shorts";
	json meta = {{"snippet", {{"title", title}, {"description", desc.substr(0, 4900)}, {"categoryId", "20"}}},
		     {"status", {{"privacyStatus", rq.privacy.empty() ? "public" : rq.privacy}, {"selfDeclaredMadeForKids", false}}}};
	auto r = http_request("POST",
			      "https://www.googleapis.com/upload/youtube/v3/videos?uploadType=resumable&part=snippet,status",
			      {{"Authorization", "Bearer " + tok},
			       {"Content-Type", "application/json; charset=UTF-8"},
			       {"X-Upload-Content-Type", "video/mp4"},
			       {"X-Upload-Content-Length", std::to_string(size)}},
			      meta.dump());
	if (r.status != 200 || !r.headers.count("location")) {
		res.error = api_error(r);
		return res;
	}
	std::string loc = r.headers["location"];
	const uint64_t CH = 8ull * 1024 * 1024; // múltiplo de 256 KiB
	uint64_t off = 0;
	HttpResponse last;
	while (off < size) {
		uint64_t len = std::min(CH, size - off);
		std::string chunk;
		if (!read_range(rq.file, off, len, chunk)) {
			res.error = "No se pudo leer el vídeo";
			return res;
		}
		last = http_request("PUT", loc,
				    {{"Content-Type", "video/mp4"},
				     {"Content-Range", "bytes " + std::to_string(off) + "-" + std::to_string(off + len - 1) + "/" +
							       std::to_string(size)}},
				    chunk, 600);
		if (last.status == 308) {
			off += len;
			prog((double)off / size);
			continue;
		}
		if (last.status == 200 || last.status == 201) {
			off = size;
			break;
		}
		res.error = api_error(last);
		return res;
	}
	prog(1.0);
	json v = parse_or_empty(last.body);
	res.ok = v.contains("id");
	res.id = v.value("id", "");
	res.url = "https://youtube.com/shorts/" + res.id;
	if (v.contains("status") && v["status"].value("privacyStatus", "") == "private" && rq.privacy != "private")
		res.note = "YouTube dejó el vídeo en privado (proyecto de API sin auditoría)";
	if (!res.ok)
		res.error = api_error(last);
	return res;
}

static PublishResult up_tiktok(const PublishRequest &rq, json &tokens, const json &app, ProgressFn prog)
{
	PublishResult res;
	std::string tok = ensure_tiktok_token(tokens, app);
	if (tok.empty()) {
		res.error = "La sesión de TikTok caducó: vuelve a conectar la cuenta";
		return res;
	}
	std::vector<std::pair<std::string, std::string>> H = {{"Authorization", "Bearer " + tok},
							       {"Content-Type", "application/json; charset=UTF-8"}};
	// 1) información del creador (obligatoria antes de publicar)
	auto ci = http_request("POST", "https://open.tiktokapis.com/v2/post/publish/creator_info/query/", H, "{}");
	json cj = parse_or_empty(ci.body);
	if (ci.status != 200) {
		res.error = api_error(ci);
		return res;
	}
	std::string privacy = "SELF_ONLY";
	std::vector<std::string> opts;
	if (cj.contains("data") && cj["data"].contains("privacy_level_options"))
		for (auto &o : cj["data"]["privacy_level_options"])
			opts.push_back(o.get<std::string>());
	std::string want = rq.privacy == "public" ? "PUBLIC_TO_EVERYONE" : (rq.privacy == "friends" ? "MUTUAL_FOLLOW_FRIENDS" : "SELF_ONLY");
	for (auto &o : opts)
		if (o == want)
			privacy = want;
	if (privacy != want)
		res.note = "TikTok solo permitió '" + privacy + "' para esta app (sin auditoría: solo privado)";

	uint64_t size = fs::file_size(fs::u8path(rq.file));
	uint64_t chunk = size <= 64ull * 1024 * 1024 ? size : 10ull * 1024 * 1024;
	uint64_t count = size <= 64ull * 1024 * 1024 ? 1 : size / chunk; // el último trozo absorbe el resto
	std::string caption = rq.title + "\n" + rq.description;
	json body = {{"post_info", {{"title", caption.substr(0, 2000)}, {"privacy_level", privacy},
				    {"disable_duet", false}, {"disable_comment", false}, {"disable_stitch", false}}},
		     {"source_info", {{"source", "FILE_UPLOAD"}, {"video_size", size}, {"chunk_size", chunk},
				      {"total_chunk_count", count}}}};
	auto in = http_request("POST", "https://open.tiktokapis.com/v2/post/publish/video/init/", H, body.dump());
	json ij = parse_or_empty(in.body);
	if (in.status != 200 || !ij.contains("data") || !ij["data"].contains("upload_url")) {
		res.error = api_error(in);
		return res;
	}
	std::string upload_url = ij["data"]["upload_url"], publish_id = ij["data"].value("publish_id", "");
	for (uint64_t i = 0; i < count; i++) {
		uint64_t off = i * chunk;
		uint64_t len = (i + 1 == count) ? size - off : chunk;
		std::string data;
		if (!read_range(rq.file, off, len, data)) {
			res.error = "No se pudo leer el vídeo";
			return res;
		}
		auto up = http_request("PUT", upload_url,
				       {{"Content-Type", "video/mp4"},
					{"Content-Range", "bytes " + std::to_string(off) + "-" + std::to_string(off + len - 1) + "/" +
								  std::to_string(size)}},
				       data, 600);
		if (up.status != 200 && up.status != 201 && up.status != 206) {
			res.error = api_error(up);
			return res;
		}
		prog((double)(off + len) / size * 0.9);
	}
	// 2) estado
	for (int k = 0; k < 40; k++) {
		std::this_thread::sleep_for(std::chrono::seconds(3));
		auto st = http_request("POST", "https://open.tiktokapis.com/v2/post/publish/status/fetch/", H,
				       json{{"publish_id", publish_id}}.dump());
		json sj = parse_or_empty(st.body);
		std::string s = sj.contains("data") ? sj["data"].value("status", "") : "";
		if (s == "PUBLISH_COMPLETE") {
			res.ok = true;
			if (sj["data"].contains("publicaly_available_post_id") && sj["data"]["publicaly_available_post_id"].size())
				res.id = sj["data"]["publicaly_available_post_id"][0].dump();
			break;
		}
		if (s == "FAILED") {
			res.error = "TikTok rechazó el vídeo: " + sj["data"].value("fail_reason", "");
			return res;
		}
	}
	prog(1.0);
	if (!res.ok) { // sigue procesando en TikTok
		res.ok = true;
		res.note += (res.note.empty() ? "" : " · ") + std::string("TikTok aún lo está procesando; puede tardar unos minutos en verse en tu perfil");
	}
	res.id = res.id.empty() ? publish_id : res.id;
	return res;
}

static json find_page(const json &tokens)
{
	auto m = tokens.value("meta", json::object());
	std::string sel = m.value("selected_page", "");
	for (auto &p : m.value("pages", json::array()))
		if (p.value("id", "") == sel)
			return p;
	return json::object();
}

static PublishResult up_facebook(const PublishRequest &rq, json &tokens, const json &app, ProgressFn prog)
{
	PublishResult res;
	json page = find_page(tokens);
	if (page.empty()) {
		res.error = "No hay ninguna página de Facebook seleccionada";
		return res;
	}
	std::string gv = graph_ver(app), pid = page["id"], ptok = page["token"];
	auto st = http_request("POST", "https://graph.facebook.com/" + gv + "/" + pid + "/video_reels",
			       {{"Content-Type", "application/x-www-form-urlencoded"}},
			       form_encode({{"upload_phase", "start"}, {"access_token", ptok}}));
	json sj = parse_or_empty(st.body);
	if (st.status != 200 || !sj.contains("video_id")) {
		res.error = api_error(st);
		return res;
	}
	std::string vid = sj["video_id"];
	std::string upurl = sj.value("upload_url", "https://rupload.facebook.com/video-upload/" + gv + "/" + vid);
	uint64_t size = fs::file_size(fs::u8path(rq.file));
	std::string data;
	if (!read_range(rq.file, 0, size, data)) {
		res.error = "No se pudo leer el vídeo";
		return res;
	}
	auto up = http_request("POST", upurl,
			       {{"Authorization", "OAuth " + ptok}, {"offset", "0"}, {"file_size", std::to_string(size)}}, data, 900);
	if (up.status != 200) {
		res.error = api_error(up);
		return res;
	}
	prog(0.9);
	auto fin = http_request("POST", "https://graph.facebook.com/" + gv + "/" + pid + "/video_reels",
				{{"Content-Type", "application/x-www-form-urlencoded"}},
				form_encode({{"upload_phase", "finish"},
					     {"video_id", vid},
					     {"video_state", "PUBLISHED"},
					     {"description", rq.title + "\n\n" + rq.description},
					     {"access_token", ptok}}));
	json fj = parse_or_empty(fin.body);
	if (fin.status != 200 || !fj.value("success", false)) {
		res.error = api_error(fin);
		return res;
	}
	prog(1.0);
	res.ok = true;
	res.id = vid;
	res.url = "https://www.facebook.com/reel/" + vid;
	res.note = "Facebook procesa el reel unos minutos antes de mostrarlo";
	return res;
}

static PublishResult up_instagram(const PublishRequest &rq, json &tokens, const json &app, ProgressFn prog)
{
	PublishResult res;
	json page = find_page(tokens);
	if (page.empty() || !page.contains("ig")) {
		res.error = "La página seleccionada no tiene una cuenta profesional de Instagram vinculada";
		return res;
	}
	std::string gv = graph_ver(app), ig = page["ig"]["id"];
	std::string tok = tokens["meta"].value("user_token", "");
	auto cr = http_request("POST", "https://graph.facebook.com/" + gv + "/" + ig + "/media",
			       {{"Content-Type", "application/x-www-form-urlencoded"}},
			       form_encode({{"media_type", "REELS"},
					    {"upload_type", "resumable"},
					    {"caption", (rq.title + "\n\n" + rq.description).substr(0, 2200)},
					    {"share_to_feed", "true"},
					    {"access_token", tok}}));
	json cj = parse_or_empty(cr.body);
	if (cr.status != 200 || !cj.contains("id")) {
		res.error = api_error(cr);
		return res;
	}
	std::string cid = cj["id"];
	std::string uri = cj.value("uri", "https://rupload.facebook.com/ig-api-upload/" + gv + "/" + cid);
	uint64_t size = fs::file_size(fs::u8path(rq.file));
	std::string data;
	if (!read_range(rq.file, 0, size, data)) {
		res.error = "No se pudo leer el vídeo";
		return res;
	}
	auto up = http_request("POST", uri, {{"Authorization", "OAuth " + tok}, {"offset", "0"}, {"file_size", std::to_string(size)}},
			       data, 900);
	if (up.status != 200) {
		res.error = api_error(up);
		return res;
	}
	prog(0.7);
	for (int k = 0; k < 60; k++) {
		std::this_thread::sleep_for(std::chrono::seconds(4));
		auto st = http_request("GET", "https://graph.facebook.com/" + gv + "/" + cid + "?fields=status_code,status&access_token=" + url_encode(tok), {}, "");
		std::string code = parse_or_empty(st.body).value("status_code", "");
		if (code == "FINISHED")
			break;
		if (code == "ERROR" || code == "EXPIRED") {
			res.error = "Instagram no pudo procesar el vídeo: " + parse_or_empty(st.body).value("status", code);
			return res;
		}
	}
	prog(0.9);
	auto pb = http_request("POST", "https://graph.facebook.com/" + gv + "/" + ig + "/media_publish",
			       {{"Content-Type", "application/x-www-form-urlencoded"}},
			       form_encode({{"creation_id", cid}, {"access_token", tok}}));
	json pj = parse_or_empty(pb.body);
	if (pb.status != 200 || !pj.contains("id")) {
		res.error = api_error(pb);
		return res;
	}
	prog(1.0);
	res.ok = true;
	res.id = pj["id"];
	auto pl = http_request("GET", "https://graph.facebook.com/" + gv + "/" + res.id + "?fields=permalink&access_token=" + url_encode(tok), {}, "");
	res.url = parse_or_empty(pl.body).value("permalink", "");
	return res;
}

PublishResult publish_video(const PublishRequest &rq, json &tokens, const json &app, ProgressFn progress)
{
	try {
		if (rq.platform == "youtube")
			return up_youtube(rq, tokens, app, progress);
		if (rq.platform == "tiktok")
			return up_tiktok(rq, tokens, app, progress);
		if (rq.platform == "facebook")
			return up_facebook(rq, tokens, app, progress);
		if (rq.platform == "instagram")
			return up_instagram(rq, tokens, app, progress);
	} catch (const std::exception &e) {
		PublishResult r;
		r.error = std::string("error interno: ") + e.what();
		return r;
	}
	PublishResult r;
	r.error = "plataforma desconocida";
	return r;
}
