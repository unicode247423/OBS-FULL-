# SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
# Crea obs.lib, obs-frontend-api.lib y w32-pthreads.lib (bibliotecas de importación de MSVC) a partir de los .dll
# OFICIALES de OBS 32.2.2, igual que scripts/build-cross.sh hace con dlltool para mingw. Necesita dumpbin y lib (VS).
param([Parameter(Mandatory)][string]$BinDir, [Parameter(Mandatory)][string]$OutDir)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
foreach ($name in 'obs', 'obs-frontend-api', 'w32-pthreads') {
  $dll = Join-Path $BinDir "$name.dll"
  if (-not (Test-Path $dll)) { throw "No se encuentra $dll" }
  $lines = & dumpbin /nologo /exports $dll
  $syms = foreach ($l in $lines) { if ($l -match '^\s+\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]{8}\s+(\S+)') { $Matches[1] } }
  if (-not $syms) { throw "dumpbin no devolvió exportaciones de $dll" }
  $def = Join-Path $OutDir "$name.def"
  @("LIBRARY $name.dll", 'EXPORTS') + $syms | Set-Content -Encoding ascii $def
  & lib /nologo /machine:x64 "/def:$def" "/out:$(Join-Path $OutDir "$name.lib")"
  if ($LASTEXITCODE -ne 0) { throw "lib.exe falló con $name" }
  Write-Host "$name.lib: $($syms.Count) exportaciones"
}
