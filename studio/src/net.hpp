/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — cliente HTTPS mínimo (WinHTTP en Windows, sin dependencias)
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

struct HttpResponse {
	int status = 0;
	std::string body;
	std::map<std::string, std::string> headers; // claves en minúsculas
	std::string error;                           // error de red (status 0)
};

// body_provider: si no es nulo, se usa en lugar de 'body' (para subir trozos de archivo sin copiarlos dos veces)
HttpResponse http_request(const std::string &method, const std::string &url,
			  const std::vector<std::pair<std::string, std::string>> &headers, const std::string &body,
			  int timeout_s = 120);

std::string url_encode(const std::string &s);
std::string form_encode(const std::vector<std::pair<std::string, std::string>> &kv);

// Cifrado local de tokens (DPAPI del usuario de Windows)
std::string protect_data(const std::string &plain);
std::string unprotect_data(const std::string &blob);

std::string random_token(size_t bytes);
std::string base64url(const std::string &bin);
std::string sha256_bin(const std::string &s);
