/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — ONNX Runtime cargado en tiempo de ejecución (C API). Si la biblioteca no está, el
// motor de visión lo dice y el resto de PRO para OBS Studio sigue funcionando.
#pragma once
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#include "onnxruntime_c_api.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

struct OrtLite {
	const OrtApi *api = nullptr;
	OrtEnv *env = nullptr;
	OrtMemoryInfo *mem = nullptr;
	OrtAllocator *alloc = nullptr;
	std::string error, version;
	void *dml_append = nullptr; // OrtSessionOptionsAppendExecutionProvider_DML (solo en la DLL con DirectML)

	bool ok(OrtStatus *st, const char *what)
	{
		if (!st)
			return true;
		error = std::string(what) + ": " + api->GetErrorMessage(st);
		api->ReleaseStatus(st);
		return false;
	}

	bool load(const fs::path &dir)
	{
#ifdef _WIN32
		SetDllDirectoryW(dir.wstring().c_str()); // DirectML.dll y los proveedores junto a onnxruntime.dll
		HMODULE h = LoadLibraryW((dir / L"onnxruntime.dll").wstring().c_str());
		if (!h) {
			error = "No se encontró onnxruntime.dll en " + dir.string();
			return false;
		}
		auto base_fn = (const OrtApiBase *(*)(void))GetProcAddress(h, "OrtGetApiBase");
		dml_append = (void *)GetProcAddress(h, "OrtSessionOptionsAppendExecutionProvider_DML");
#else
		void *h = dlopen((dir / "libonnxruntime.so").c_str(), RTLD_NOW);
		if (!h)
			h = dlopen("libonnxruntime.so", RTLD_NOW);
		if (!h) {
			error = std::string("No se encontró libonnxruntime.so: ") + dlerror();
			return false;
		}
		auto base_fn = (const OrtApiBase *(*)(void))dlsym(h, "OrtGetApiBase");
#endif
		if (!base_fn) {
			error = "OrtGetApiBase no disponible";
			return false;
		}
		const OrtApiBase *base = base_fn();
		version = base->GetVersionString();
		// La DLL puede ser más antigua que las cabeceras: pedir la versión más alta que conozca.
		int minor = 0;
		if (sscanf(version.c_str(), "1.%d", &minor) != 1)
			minor = 16;
		api = base->GetApi(std::min(ORT_API_VERSION, minor)); // en 1.x la versión de la API es el número menor
		if (!api) {
			error = "ONNX Runtime demasiado antiguo (" + version + ")";
			return false;
		}
		if (!ok(api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "aivc-vision", &env), "CreateEnv"))
			return false;
		if (!ok(api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &mem), "MemoryInfo"))
			return false;
		return ok(api->GetAllocatorWithDefaultOptions(&alloc), "Allocator");
	}
};

struct OrtModel {
	OrtLite *o = nullptr;
	OrtSession *s = nullptr;
	std::vector<std::string> in_names, out_names;
	bool gpu = false;

	bool open(OrtLite &ort, const fs::path &file, int threads, bool try_dml)
	{
		o = &ort;
		const OrtApi *a = ort.api;
		OrtSessionOptions *so = nullptr;
		if (!ort.ok(a->CreateSessionOptions(&so), "SessionOptions"))
			return false;
		a->SetIntraOpNumThreads(so, threads);
		a->SetInterOpNumThreads(so, 1);
		a->SetSessionGraphOptimizationLevel(so, ORT_ENABLE_ALL);
		if (try_dml && ort.dml_append) {
			a->DisableMemPattern(so);
			a->SetSessionExecutionMode(so, ORT_SEQUENTIAL);
			typedef OrtStatus *(ORT_API_CALL * dml_fn)(OrtSessionOptions *, int);
			OrtStatus *st = ((dml_fn)ort.dml_append)(so, 0);
			if (st)
				a->ReleaseStatus(st);
			else
				gpu = true;
		}
#ifdef _WIN32
		OrtStatus *st = a->CreateSession(ort.env, file.wstring().c_str(), so, &s);
#else
		OrtStatus *st = a->CreateSession(ort.env, file.c_str(), so, &s);
#endif
		a->ReleaseSessionOptions(so);
		if (!ort.ok(st, ("Modelo " + file.filename().string()).c_str()))
			return false;
		size_t n = 0;
		a->SessionGetInputCount(s, &n);
		for (size_t i = 0; i < n; i++) {
			char *nm = nullptr;
			a->SessionGetInputName(s, i, ort.alloc, &nm);
			in_names.push_back(nm);
			ort.alloc->Free(ort.alloc, nm);
		}
		a->SessionGetOutputCount(s, &n);
		for (size_t i = 0; i < n; i++) {
			char *nm = nullptr;
			a->SessionGetOutputName(s, i, ort.alloc, &nm);
			out_names.push_back(nm);
			ort.alloc->Free(ort.alloc, nm);
		}
		return true;
	}

	// Una entrada float; devuelve todas las salidas (float) en orden.
	bool run(std::vector<float> &input, const std::vector<int64_t> &shape, std::vector<std::vector<float>> &outs)
	{
		const OrtApi *a = o->api;
		OrtValue *in = nullptr;
		if (!o->ok(a->CreateTensorWithDataAsOrtValue(o->mem, input.data(), input.size() * sizeof(float), shape.data(), shape.size(),
							     ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in),
			   "Tensor"))
			return false;
		std::vector<const char *> on;
		for (auto &n : out_names)
			on.push_back(n.c_str());
		const char *inn = in_names[0].c_str();
		std::vector<OrtValue *> ov(on.size(), nullptr);
		OrtStatus *st = a->Run(s, nullptr, &inn, &in, 1, on.data(), on.size(), ov.data());
		a->ReleaseValue(in);
		if (!o->ok(st, "Run"))
			return false;
		outs.resize(ov.size());
		for (size_t i = 0; i < ov.size(); i++) {
			OrtTensorTypeAndShapeInfo *info = nullptr;
			a->GetTensorTypeAndShape(ov[i], &info);
			size_t cnt = 0;
			a->GetTensorShapeElementCount(info, &cnt);
			a->ReleaseTensorTypeAndShapeInfo(info);
			float *p = nullptr;
			a->GetTensorMutableData(ov[i], (void **)&p);
			outs[i].assign(p, p + cnt);
			a->ReleaseValue(ov[i]);
		}
		return true;
	}
};
