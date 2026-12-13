# AI Game Booster — Fase 0: investigación y arquitectura

Aplicación independiente para Windows (no depende de OBS ni de AI Viral Clips). Rama `ai-game-booster`, carpeta
`game-booster/`. Primer equipo de validación: Windows 11 Pro · Ryzen 7 5700X · RTX 3070 8 GB · 32 GB · B550 AORUS ELITE AX V2.

## 1. APIs oficiales elegidas

| Área | API | Por qué | Licencia / distribución | Fase |
|---|---|---|---|---|
| GPU NVIDIA (lectura) | **NVML** (`nvml.dll`, la instala el controlador; en DCH está en `System32`) | API pública y estable: temperatura, uso, VRAM, frecuencias, consumo, límites de potencia, ventiladores (% y RPM), estado P, motivos de limitación, umbrales del fabricante | Solo se carga en tiempo de ejecución; no se redistribuye nada de NVIDIA | 1 |
| GPU NVIDIA (control) | NVML (`nvmlDeviceSetFanSpeed_v2`, `SetDefaultFanSpeed_v2`, `SetFanControlPolicy`, límites de potencia) y NVAPI (SDK MIT) para lo que NVML no cubra | Son las vías oficiales; requieren administrador | NVAPI: SDK con licencia MIT en GitHub | 3 (con autorización) |
| GPU AMD | **ADLX** (GPUOpen) | Telemetría y GPU/Power/Fan Tuning oficiales, con límites por dispositivo | SDK MIT (GPUOpen) | 3 |
| GPU Intel | **IGCL** (Intel Graphics Control Library) | Telemetría, ventiladores y ajustes en Arc/iGPU | SDK MIT | 3 |
| GPU genérica | **DXGI 1.6** + contadores de Windows «GPU Engine» | Enumera cualquier GPU (fabricante, VRAM, LUID) y da la misma utilización que el Administrador de tareas | Windows SDK | 1 |
| CPU | **PDH** (`Processor Information`: % Processor Utility, % Processor Performance, Processor Frequency, % Performance Limit) + CPUID + `GetLogicalProcessorInformationEx` | Uso por núcleo, frecuencia efectiva, indicador de limitación, topología. Sin administrador | Windows SDK | 1 |
| RAM | `GlobalMemoryStatusEx`, `GetPerformanceInfo`, `GetProcessMemoryInfo` | Total, en uso, disponible, comprometida, caché, bloques del kernel, por proceso | Windows SDK | 1 |
| Procesos | Toolhelp32 + `GetProcessTimes` + `GetProcessIoCounters` | CPU, memoria, E/S por proceso | Windows SDK | 1 |
| FPS | **Intel PresentMon** (servicio + API; trazas ETW, sin inyección) | FPS, 1 %/0,1 % bajos, tiempos de fotograma de CPU y GPU en DX9-12, Vulkan y OpenGL | MIT | 6 |
| Juegos | Manifiestos documentados: Steam (`libraryfolders.vdf`, `appmanifest_*.acf`), Epic (`Manifests\*.item`), GOG/Ubisoft (registro), Riot (`RiotClientInstalls.json`), Xbox (`PackageManager`)… | Detección sin adivinar por nombre de ejecutable | — | 4 |

## 2. Temperatura y consumo del Ryzen 7 5700X (limitación real)

Windows **no expone** la temperatura ni el consumo del procesador por una API pública de modo usuario. Todas las
herramientas que los muestran cargan un **controlador de núcleo**:

* **WinRing0**: Windows Defender lo marca como vulnerable (CVE-2020-14979); descartado.
* **AMD Ryzen Master Monitoring SDK**: vía oficial de AMD, pero instala su propio controlador.
* **PawnIO**: controlador firmado que sustituyó a WinRing0 en LibreHardwareMonitor; se instala aparte.

Instalar controladores **no está autorizado**, así que en la Fase 1 la temperatura y el consumo del CPU aparecen como
«no disponible» con el motivo. Las zonas térmicas ACPI se muestran aparte y rotuladas: **no son** la temperatura del
núcleo. Para activarlas hace falta tu decisión sobre el Ryzen Master Monitoring SDK o PawnIO (qué se instala, riesgos y
cómo se desinstala se presentarán antes).

## 3. Arquitectura

```
AIGameBooster.exe (Qt 6)          agb-probe.exe (consola, solo lectura)        JARVIS (fase 8, herramientas tipadas)
        │                                   │                                          │
        └──────────────► agb_core (C++17, sin Qt) ◄────────────────────────────────────┘
                          ├─ Telemetry (orquestador; cada motor aislado: un fallo = aviso, no caída)
                          ├─ CpuEngine (PDH + CPUID)         ├─ MemEngine       ├─ ProcessEngine
                          └─ AI GPU Compatibility Engine
                               ├─ GenericGPUAdapter (DXGI + GPU Engine)   ← enumera todas las GPU
                               ├─ NVIDIAAdapter (NVML)                     ← completa las NVIDIA
                               ├─ AMDAdapter (ADLX)      [fase 3]
                               └─ IntelAdapter (IGCL)    [fase 3]
```

* **Modelo honesto** (`src/core/model.h`): cada lectura lleva estado (real / estimada / no disponible), unidad, origen
  y nota. Cada GPU declara sus capacidades (Soportado / No soportado / No implementado todavía); la interfaz oculta o
  rotula lo no soportado. Nada se sustituye por estimaciones.
* **Identificador físico estable**: UUID de NVML + bus PCI; para el resto, LUID de DXGI.
* **Monitorización separada del control**: la Fase 1 no tiene ni una sola llamada de escritura al hardware.
* **Consumo propio**: la telemetría corre en un hilo con muestreo de 1 s; la app informa su propio uso de CPU y RAM.
* **Registro**: `%LOCALAPPDATA%\AIGameBooster\logs\agb-AAAAMMDD.log`.
* **Coordinación de hardware (fase 3)**: un único dueño por parámetro (ventilador, límite de potencia), estado original
  guardado en disco antes de cambiar, verificación tras aplicar, vuelta a automático ante fallo y al arrancar si quedó
  un estado sin restaurar (por si la app se cierra de golpe).

## 4. Matriz de compatibilidad (estado al cerrar la Fase 1)

| Fabricante | Equipo | API | Estado |
|---|---|---|---|
| NVIDIA | RTX 3070 (Ampere) | NVML | Implementado y compilado; **validación en tu PC pendiente** (sonda de solo lectura) |
| AMD Ryzen | 5700X | PDH/CPUID | Implementado y compilado; temperatura/consumo no disponibles sin controlador |
| AMD Radeon | — | ADLX | Diseñado; no integrado; sin hardware para validar |
| Intel Arc / iGPU | — | IGCL | Diseñado; no integrado; sin hardware para validar |
| Cualquier GPU | — | DXGI + GPU Engine | Implementado y compilado |

## 5. Fases

0 investigación y arquitectura ✔ · 1 aplicación base y detección ✔ (pendiente de validar en tu PC) · 2 sensores de placa y
discos · 3 GPU Control (con autorización) · 4 biblioteca de juegos · 5 Game Booster · 6 FPS (PresentMon) · 7 AI Graphics ·
8 JARVIS · 9 Doctor y Cleaner · 10 producto final.
