/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — publicación con APIs oficiales (YouTube Data API v3, TikTok Content Posting API,
// Facebook Pages Reels API, Instagram Content Publishing API). Sin automatización de navegador.
#pragma once
#include <functional>
#include <string>

#include "../../engine/src/json.hpp"

using json = nlohmann::json;

struct PublishRequest {
	std::string platform;    // youtube | tiktok | facebook | instagram
	std::string file;        // ruta UTF-8 del MP4
	std::string title;
	std::string description; // incluye hashtags
	std::string privacy;     // public | unlisted | private (YouTube); public | friends | private (TikTok)
};

struct PublishResult {
	bool ok = false;
	std::string id, url, error, note;
};

using ProgressFn = std::function<void(double)>; // 0..1

// tokens: objeto completo de credenciales (se actualiza si hay renovación); app: configuración de apps
PublishResult publish_video(const PublishRequest &rq, json &tokens, const json &app, ProgressFn progress);

// OAuth
std::string oauth_start_url(const std::string &platform, const json &app, const std::string &redirect,
			    const std::string &state, const std::string &code_challenge);
std::string oauth_finish(const std::string &platform, const std::string &code, const std::string &redirect,
			 const std::string &code_verifier, const json &app, json &tokens); // "" = ok, si no, error
