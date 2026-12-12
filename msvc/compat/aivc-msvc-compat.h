/* SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
 * Etapa 0 (compilación con MSVC): compatibilidad que se inyecta con /FI desde CMake.
 * No cambia ningún archivo del plugin; solo da a MSVC funciones POSIX que mingw ya trae. */
#pragma once
#ifdef _MSC_VER
#include <time.h>
/* localtime_r (POSIX) -> localtime_s (MSVC, argumentos al revés) */
static __inline struct tm *aivc_localtime_r(const time_t *t, struct tm *out)
{
	return localtime_s(out, t) == 0 ? out : NULL;
}
#define localtime_r aivc_localtime_r
#endif
