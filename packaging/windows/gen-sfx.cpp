/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
#include "sfx.hpp" // g++ -std=c++17 -O2 -I engine/src packaging/windows/gen-sfx.cpp
#include <fstream>
#include <cstdio>
static void write_wav(const std::filesystem::path &p, const std::vector<float> &s, int rate){
 std::ofstream f(p, std::ios::binary); auto u32=[&](uint32_t v){f.write((const char*)&v,4);}; auto u16=[&](uint16_t v){f.write((const char*)&v,2);};
 f.write("RIFF",4);u32(36+s.size()*2);f.write("WAVEfmt ",8);u32(16);u16(1);u16(1);u32(rate);u32(rate*2);u16(2);u16(16);f.write("data",4);u32(s.size()*2);
 for(float v:s){int16_t q=(int16_t)std::max(-32767.f,std::min(32767.f,v*32767.f));f.write((const char*)&q,2);} }
int main(int argc, char **argv){ sfx::ensure(argc > 1 ? argv[1] : "sfx", write_wav); }
