/* SPDX-License-Identifier: GPL-2.0-or-later — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/* Compatibilidad: intrínsecos de MSVC que usa util/threading-windows.h de OBS.
 * Solo se activa al compilar con mingw-w64 (GCC). */
#pragma once
#if defined(_WIN32) && defined(__GNUC__) && !defined(_MSC_VER)
#include <intrin.h>
static inline long __iso_volatile_load32(const volatile int *p) { return __atomic_load_n(p, __ATOMIC_RELAXED); }
static inline char __iso_volatile_load8(const volatile char *p) { return __atomic_load_n(p, __ATOMIC_RELAXED); }
#ifndef _InterlockedExchange8
static inline char _InterlockedExchange8_compat(volatile char *p, char v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
#define _InterlockedExchange8 _InterlockedExchange8_compat
#endif
#endif
