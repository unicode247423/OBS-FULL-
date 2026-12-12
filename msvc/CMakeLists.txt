# SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
# Etapa 0: el MISMO plugin (mismos archivos fuente, sin cambios) compilado con MSVC contra OBS 32.2.2,
# y una prueba aparte de la cadena Qt6 de OBS (no se instala). La compilación mingw (scripts/build-cross.sh) no cambia.
cmake_minimum_required(VERSION 3.24)
project(aivc_msvc VERSION 0.12.1 LANGUAGES C CXX)

set(OBS_SOURCE_DIR "" CACHE PATH "Código fuente de obs-studio 32.2.2 (libobs/, frontend/api/, deps/w32-pthreads/)")
set(OBS_IMPLIB_DIR "" CACHE PATH "obs.lib, obs-frontend-api.lib y w32-pthreads.lib generadas desde los .dll de OBS 32.2.2")
if(NOT OBS_SOURCE_DIR OR NOT OBS_IMPLIB_DIR)
  message(FATAL_ERROR "Faltan OBS_SOURCE_DIR u OBS_IMPLIB_DIR")
endif()
get_filename_component(REPO "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

file(WRITE "${CMAKE_BINARY_DIR}/inc/obsconfig.h" "#pragma once\n#define OBS_RELEASE_CANDIDATE 0\n#define OBS_BETA 0\n")

find_package(Qt6 REQUIRED COMPONENTS Core Widgets)  # el Qt de obs-deps que usa OBS 32.2.2

# ---- el plugin (los mismos .c de scripts/build-cross.sh + PRO Vertical)
add_library(ai-viral-clips MODULE
  "${REPO}/plugin/src/aivc-plugin.c"
  "${REPO}/plugin/src/aivc-capture.c"
  "${REPO}/plugin/src/aivc-dock.c"
  "${REPO}/plugin/src/aivc-reaction.c"
  "${REPO}/plugin/src/pv-core.c"         # PRO Vertical: motor del segundo lienzo
  "${REPO}/plugin/src/pv-outputs.c"      # PRO Vertical: grabación y transmisión vertical
  "${REPO}/plugin/ui/pv-ui.cpp")         # PRO Vertical: paneles Qt nativos
set_target_properties(ai-viral-clips PROPERTIES PREFIX "" C_STANDARD 11 C_STANDARD_REQUIRED ON CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
  MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")   # /MD: el mismo CRT (UCRT) que libobs
target_include_directories(ai-viral-clips PRIVATE
  "${CMAKE_BINARY_DIR}/inc" "${OBS_SOURCE_DIR}/libobs" "${OBS_SOURCE_DIR}/frontend/api" "${OBS_SOURCE_DIR}/deps/w32-pthreads")
target_compile_definitions(ai-viral-clips PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS NOMINMAX)
target_compile_options(ai-viral-clips PRIVATE /utf-8 /W3 "$<$<COMPILE_LANGUAGE:C>:/FI${CMAKE_CURRENT_SOURCE_DIR}/compat/aivc-msvc-compat.h>" "$<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus;/permissive->")
target_link_libraries(ai-viral-clips PRIVATE
  "${OBS_IMPLIB_DIR}/obs.lib" "${OBS_IMPLIB_DIR}/obs-frontend-api.lib" "${OBS_IMPLIB_DIR}/w32-pthreads.lib"
  Qt6::Core Qt6::Widgets
  shell32 winmm ole32 uuid gdi32 crypt32 user32 advapi32)

# ---- prueba de Qt6 (NO se instala): cabeceras + moc + enlace con el Qt de obs-deps de OBS 32.2.2
set(CMAKE_AUTOMOC ON)
add_library(aivc-qt-smoke SHARED qt-smoke/qt-smoke.cpp qt-smoke/qt-smoke.hpp)
set_target_properties(aivc-qt-smoke PROPERTIES AUTOMOC ON CXX_STANDARD 17)
target_link_libraries(aivc-qt-smoke PRIVATE Qt6::Core Qt6::Widgets)
message(STATUS "Qt6 encontrado: ${Qt6_VERSION} en ${Qt6_DIR}")
