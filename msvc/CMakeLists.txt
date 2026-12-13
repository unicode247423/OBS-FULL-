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

find_package(Qt6 REQUIRED COMPONENTS Core Widgets Svg)  # el Qt de obs-deps que usa OBS 32.2.2 (Svg: iconos del Monitor PRO)

# ---- núcleo y vistas de AI Game Booster (mismo código que la app independiente, game-booster/src)
set(AGB "${REPO}/game-booster/src")
set(AGB_SOURCES
  "${AGB}/core/model.cpp" "${AGB}/core/telemetry.cpp" "${AGB}/core/history.cpp"
  "${AGB}/hw/cpu_mem_proc_win.cpp" "${AGB}/hw/gpu_adapters_win.cpp" "${AGB}/hw/storage_fans_win.cpp"
  "${AGB}/app/icons.cpp" "${AGB}/app/widgets.cpp" "${AGB}/app/monitor_views.cpp")
set_source_files_properties(${AGB_SOURCES} PROPERTIES COMPILE_DEFINITIONS "UNICODE;_UNICODE;WIN32_LEAN_AND_MEAN")

# ---- el plugin (los mismos .c de scripts/build-cross.sh + PRO Vertical)
add_library(ai-viral-clips MODULE
  "${REPO}/plugin/src/aivc-plugin.c"
  "${REPO}/plugin/src/aivc-capture.c"
  "${REPO}/plugin/src/aivc-dock.c"
  "${REPO}/plugin/src/aivc-reaction.c"
  "${REPO}/plugin/src/pv-core.c"         # PRO Vertical: motor del segundo lienzo
  "${REPO}/plugin/src/pv-outputs.c"      # PRO Vertical: grabación y transmisión vertical
  "${REPO}/plugin/ui/pv-ui.cpp"          # PRO Vertical: paneles Qt nativos
  "${REPO}/plugin/ui/obs-ctl.cpp"        # JARVIS: control total de OBS (canal JSON)
  "${REPO}/plugin/audio/aas-dsp.cpp"     # AI Audio Studio: motor DSP propio
  "${REPO}/plugin/audio/aas-engine-win.cpp" # AI Audio Studio: dispositivos y sesiones por aplicación (Core Audio)
  "${REPO}/plugin/audio/aas-filter.cpp"  # AI Audio Studio: filtro de canal de OBS
  "${REPO}/plugin/audio/aas-ui.cpp"      # AI Audio Studio: panel nativo y acciones de JARVIS
  "${REPO}/plugin/monitor/pm-obs.cpp"    # Monitor PRO: integración en la interfaz de OBS
  ${AGB_SOURCES})                        # núcleo y vistas de AI Game Booster (solo lectura)
set_target_properties(ai-viral-clips PROPERTIES PREFIX "" C_STANDARD 11 C_STANDARD_REQUIRED ON CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
  MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")   # /MD: el mismo CRT (UCRT) que libobs
target_include_directories(ai-viral-clips PRIVATE
  "${CMAKE_BINARY_DIR}/inc" "${OBS_SOURCE_DIR}/libobs" "${OBS_SOURCE_DIR}/frontend/api" "${OBS_SOURCE_DIR}/deps/w32-pthreads")
target_compile_definitions(ai-viral-clips PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS NOMINMAX)
target_compile_options(ai-viral-clips PRIVATE /utf-8 /W3 "$<$<COMPILE_LANGUAGE:C>:/FI${CMAKE_CURRENT_SOURCE_DIR}/compat/aivc-msvc-compat.h>" "$<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus;/permissive->")
target_link_libraries(ai-viral-clips PRIVATE
  "${OBS_IMPLIB_DIR}/obs.lib" "${OBS_IMPLIB_DIR}/obs-frontend-api.lib" "${OBS_IMPLIB_DIR}/w32-pthreads.lib"
  Qt6::Core Qt6::Widgets Qt6::Svg
  pdh dxgi psapi oleaut32 wbemuuid
  shell32 winmm ole32 uuid gdi32 crypt32 user32 advapi32 version)

# ---- prueba de Qt6 (NO se instala): cabeceras + moc + enlace con el Qt de obs-deps de OBS 32.2.2
set(CMAKE_AUTOMOC ON)
add_library(aivc-qt-smoke SHARED qt-smoke/qt-smoke.cpp qt-smoke/qt-smoke.hpp)
set_target_properties(aivc-qt-smoke PROPERTIES AUTOMOC ON CXX_STANDARD 17)
target_link_libraries(aivc-qt-smoke PRIVATE Qt6::Core Qt6::Widgets)
message(STATUS "Qt6 encontrado: ${Qt6_VERSION} en ${Qt6_DIR}")

# ---- AI Audio Studio: pruebas automáticas del DSP y sonda de solo lectura del motor (NO se instalan en OBS)
add_executable(aas-dsp-test "${REPO}/tests/audio/aas-dsp-test.cpp" "${REPO}/plugin/audio/aas-dsp.cpp")
set_target_properties(aas-dsp-test PROPERTIES CXX_STANDARD 17 MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_compile_options(aas-dsp-test PRIVATE /utf-8 /W3)
add_executable(aas-probe "${REPO}/tests/audio/aas-probe.cpp" "${REPO}/plugin/audio/aas-engine-win.cpp")
set_target_properties(aas-probe PROPERTIES CXX_STANDARD 17 MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_compile_definitions(aas-probe PRIVATE NOMINMAX)
target_compile_options(aas-probe PRIVATE /utf-8 /W3)
target_link_libraries(aas-probe PRIVATE ole32 uuid version)
