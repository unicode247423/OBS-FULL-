/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — cliente HTTPS mínimo con WinHTTP y utilidades criptográficas del sistema
#include "net.hpp"

#include <algorithm>
#include <cstring>
#include <random>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <winhttp.h>
#endif

static std::wstring widen(const std::string &s)
{
#ifdef _WIN32
	int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
	std::wstring w(n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
	return w;
#else
	return std::wstring(s.begin(), s.end());
#endif
}

#ifdef _WIN32
static std::string narrow(const std::wstring &w)
{
	int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	std::string s(n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
	return s;
}
#endif

std::string url_encode(const std::string &s)
{
	static const char *hex = "0123456789ABCDEF";
	std::string o;
	for (unsigned char c : s) {
		if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
			o += (char)c;
		else {
			o += '%';
			o += hex[c >> 4];
			o += hex[c & 15];
		}
	}
	return o;
}

std::string form_encode(const std::vector<std::pair<std::string, std::string>> &kv)
{
	std::string o;
	for (auto &p : kv) {
		if (!o.empty())
			o += '&';
		o += url_encode(p.first) + "=" + url_encode(p.second);
	}
	return o;
}

HttpResponse http_request(const std::string &method, const std::string &url,
			  const std::vector<std::pair<std::string, std::string>> &headers, const std::string &body,
			  int timeout_s)
{
	HttpResponse r;
#ifdef _WIN32
	std::wstring wurl = widen(url);
	URL_COMPONENTS uc{};
	uc.dwStructSize = sizeof(uc);
	wchar_t host[256], path[4096];
	uc.lpszHostName = host;
	uc.dwHostNameLength = 256;
	uc.lpszUrlPath = path;
	uc.dwUrlPathLength = 4096;
	wchar_t extra[8192];
	uc.lpszExtraInfo = extra;
	uc.dwExtraInfoLength = 8192;
	if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
		r.error = "URL no válida";
		return r;
	}
	std::wstring fullpath = std::wstring(path, uc.dwUrlPathLength) + std::wstring(extra, uc.dwExtraInfoLength);
	HINTERNET ses = WinHttpOpen(L"AIViralClips-Studio/0.2", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
				    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!ses) {
		r.error = "WinHttpOpen falló";
		return r;
	}
	WinHttpSetTimeouts(ses, 15000, 20000, timeout_s * 1000, timeout_s * 1000);
	HINTERNET con = WinHttpConnect(ses, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0);
	HINTERNET req = con ? WinHttpOpenRequest(con, widen(method).c_str(), fullpath.c_str(), nullptr,
						 WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
						 uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
			    : nullptr;
	if (!req) {
		r.error = "no se pudo abrir la conexión";
		if (con)
			WinHttpCloseHandle(con);
		WinHttpCloseHandle(ses);
		return r;
	}
	std::wstring hdrs;
	for (auto &h : headers)
		hdrs += widen(h.first + ": " + h.second + "\r\n");
	BOOL ok = WinHttpSendRequest(req, hdrs.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdrs.c_str(),
				     hdrs.empty() ? 0 : (DWORD)-1L, body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(),
				     (DWORD)body.size(), (DWORD)body.size(), 0);
	if (ok)
		ok = WinHttpReceiveResponse(req, nullptr);
	if (!ok) {
		r.error = "error de red " + std::to_string(GetLastError());
	} else {
		DWORD code = 0, sz = sizeof(code);
		WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
				    &code, &sz, WINHTTP_NO_HEADER_INDEX);
		r.status = (int)code;
		DWORD hlen = 0;
		WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &hlen,
				    WINHTTP_NO_HEADER_INDEX);
		if (hlen) {
			std::wstring raw(hlen / sizeof(wchar_t), L'\0');
			if (WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, raw.data(),
						&hlen, WINHTTP_NO_HEADER_INDEX)) {
				std::string s = narrow(raw);
				size_t pos = 0;
				while (pos < s.size()) {
					size_t e = s.find("\r\n", pos);
					if (e == std::string::npos)
						e = s.size();
					std::string line = s.substr(pos, e - pos);
					size_t c = line.find(':');
					if (c != std::string::npos) {
						std::string k = line.substr(0, c);
						std::transform(k.begin(), k.end(), k.begin(), ::tolower);
						size_t vs = line.find_first_not_of(' ', c + 1);
						r.headers[k] = vs == std::string::npos ? "" : line.substr(vs);
					}
					pos = e + 2;
				}
			}
		}
		for (;;) {
			DWORD avail = 0;
			if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0)
				break;
			std::string chunk(avail, '\0');
			DWORD got = 0;
			if (!WinHttpReadData(req, chunk.data(), avail, &got) || got == 0)
				break;
			r.body.append(chunk.data(), got);
		}
	}
	WinHttpCloseHandle(req);
	WinHttpCloseHandle(con);
	WinHttpCloseHandle(ses);
#else
	(void)method;
	(void)url;
	(void)headers;
	(void)body;
	(void)timeout_s;
	r.error = "publicación solo disponible en Windows";
#endif
	return r;
}

std::string protect_data(const std::string &plain)
{
#ifdef _WIN32
	DATA_BLOB in{(DWORD)plain.size(), (BYTE *)plain.data()}, out{};
	if (!CryptProtectData(&in, L"AIViralClips", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
		return "";
	std::string s((char *)out.pbData, out.cbData);
	LocalFree(out.pbData);
	return s;
#else
	return plain;
#endif
}

std::string unprotect_data(const std::string &blob)
{
#ifdef _WIN32
	DATA_BLOB in{(DWORD)blob.size(), (BYTE *)blob.data()}, out{};
	if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
		return "";
	std::string s((char *)out.pbData, out.cbData);
	LocalFree(out.pbData);
	return s;
#else
	return blob;
#endif
}

std::string random_token(size_t bytes)
{
	std::string s(bytes, '\0');
#ifdef _WIN32
	BCryptGenRandom(nullptr, (PUCHAR)s.data(), (ULONG)bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
#else
	std::random_device rd;
	for (auto &c : s)
		c = (char)(rd() & 0xFF);
#endif
	return s;
}

std::string base64url(const std::string &bin)
{
	static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	std::string o;
	size_t i = 0;
	for (; i + 2 < bin.size(); i += 3) {
		uint32_t v = ((uint8_t)bin[i] << 16) | ((uint8_t)bin[i + 1] << 8) | (uint8_t)bin[i + 2];
		o += t[(v >> 18) & 63];
		o += t[(v >> 12) & 63];
		o += t[(v >> 6) & 63];
		o += t[v & 63];
	}
	if (i + 1 == bin.size()) {
		uint32_t v = ((uint8_t)bin[i] << 16);
		o += t[(v >> 18) & 63];
		o += t[(v >> 12) & 63];
	} else if (i + 2 == bin.size()) {
		uint32_t v = ((uint8_t)bin[i] << 16) | ((uint8_t)bin[i + 1] << 8);
		o += t[(v >> 18) & 63];
		o += t[(v >> 12) & 63];
		o += t[(v >> 6) & 63];
	}
	return o;
}

// SHA-256 portable (para PKCE)
std::string sha256_bin(const std::string &msg)
{
	static const uint32_t k[64] = {
		0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
		0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
		0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
		0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
		0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
		0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
		0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
		0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
	uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	std::string m = msg;
	uint64_t bitlen = (uint64_t)msg.size() * 8;
	m += (char)0x80;
	while (m.size() % 64 != 56)
		m += (char)0;
	for (int i = 7; i >= 0; i--)
		m += (char)((bitlen >> (i * 8)) & 0xFF);
	auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
	for (size_t off = 0; off < m.size(); off += 64) {
		uint32_t w[64];
		for (int i = 0; i < 16; i++)
			w[i] = ((uint8_t)m[off + 4 * i] << 24) | ((uint8_t)m[off + 4 * i + 1] << 16) |
			       ((uint8_t)m[off + 4 * i + 2] << 8) | (uint8_t)m[off + 4 * i + 3];
		for (int i = 16; i < 64; i++) {
			uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
			uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
		for (int i = 0; i < 64; i++) {
			uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
			uint32_t ch = (e & f) ^ (~e & g);
			uint32_t t1 = hh + S1 + ch + k[i] + w[i];
			uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
			uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
			uint32_t t2 = S0 + mj;
			hh = g;
			g = f;
			f = e;
			e = d + t1;
			d = c;
			c = b;
			b = a;
			a = t1 + t2;
		}
		h[0] += a;
		h[1] += b;
		h[2] += c;
		h[3] += d;
		h[4] += e;
		h[5] += f;
		h[6] += g;
		h[7] += hh;
	}
	std::string out;
	for (int i = 0; i < 8; i++)
		for (int j = 3; j >= 0; j--)
			out += (char)((h[i] >> (j * 8)) & 0xFF);
	return out;
}
