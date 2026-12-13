# AI Game Booster — Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
cmake_minimum_required(VERSION 3.24)
project(AIGameBooster VERSION 0.2.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(MSVC)
  add_compile_options(/utf-8 /W4 /permissive- /Zc:__cplusplus)
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
endif()

# núcleo: telemetría y adaptadores (sin Qt; lo usan la app, la sonda y las pruebas)
add_library(agb_core STATIC
  src/core/model.cpp
  src/core/telemetry.cpp
  src/core/history.cpp
  src/hw/cpu_mem_proc_win.cpp
  src/hw/storage_fans_win.cpp
  src/hw/gpu_adapters_win.cpp)
target_include_directories(agb_core PUBLIC src)
if(WIN32)
  target_link_libraries(agb_core PUBLIC pdh dxgi psapi ole32 oleaut32 wbemuuid)
endif()

# sonda de solo lectura (consola)
add_executable(agb-probe src/tools/agb-probe.cpp)
target_link_libraries(agb-probe PRIVATE agb_core)

# pruebas automáticas
add_executable(agb-tests tests/agb-tests.cpp)
target_link_libraries(agb-tests PRIVATE agb_core)

# aplicación (Qt 6 Widgets)
find_package(Qt6 COMPONENTS Core Gui Widgets Svg)
if(Qt6_FOUND)
  add_executable(AIGameBooster WIN32 src/app/main.cpp src/app/widgets.cpp src/app/icons.cpp src/app/monitor_views.cpp)
  target_link_libraries(AIGameBooster PRIVATE agb_core Qt6::Widgets Qt6::Svg)
  message(STATUS "Qt6 ${Qt6_VERSION}: se compila la aplicación")
else()
  message(WARNING "Qt6 no encontrado: solo núcleo, sonda y pruebas")
endif()
