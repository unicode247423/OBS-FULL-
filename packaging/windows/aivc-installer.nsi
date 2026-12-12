; Instalador de PRO para OBS Studio (Windows x64)
; makensis -DVERSION=0.9.0 aivc-installer.nsi
Unicode true
ManifestDPIAware true
!ifndef VERSION
  !define VERSION "0.9.0"
!endif
!define PRODUCT "PRO para OBS Studio"
!define PUBLISHER "PRO para OBS Studio"
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\AIViralClips"
!define PLUGIN "ai-viral-clips"

Name "${PRODUCT} ${VERSION}"
OutFile "out/AIViralClips-${VERSION}-Instalador.exe"
RequestExecutionLevel admin
SetCompressor /SOLID lzma
SetCompressorDictSize 64
InstallDir "$LOCALAPPDATA\AIViralClips\engine"
ShowInstDetails show
ShowUnInstDetails show
BrandingText "${PRODUCT} ${VERSION}"

VIProductVersion "${VERSION}.0"
VIAddVersionKey /LANG=1034 "ProductName" "${PRODUCT}"
VIAddVersionKey /LANG=1034 "FileDescription" "Instalador de ${PRODUCT} para OBS Studio"
VIAddVersionKey /LANG=1034 "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=1034 "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=1034 "CompanyName" "${PUBLISHER}"
VIAddVersionKey /LANG=1034 "LegalCopyright" "${PUBLISHER}"

!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "x64.nsh"
!include "FileFunc.nsh"
!include "StrFunc.nsh"
${StrStr}
${UnStrStr}

!define MUI_ICON "aivc.ico"
!define MUI_UNICON "aivc.ico"
!define MUI_WELCOMEFINISHPAGE_BITMAP "wizard.bmp"
!define MUI_UNWELCOMEFINISHPAGE_BITMAP "wizard.bmp"
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_RIGHT
!define MUI_HEADERIMAGE_BITMAP "header.bmp"
!define MUI_ABORTWARNING

!define MUI_WELCOMEPAGE_TEXT "$(TXT_WELCOME)"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "root/LICENCIA.txt"
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "$(TXT_RUN_OBS)"
!define MUI_FINISHPAGE_RUN_FUNCTION RunObs
!define MUI_FINISHPAGE_SHOWREADME "$INSTDIR\LEEME.txt"
!define MUI_FINISHPAGE_SHOWREADME_TEXT "$(TXT_README)"
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "Spanish"
!insertmacro MUI_LANGUAGE "English"

LangString TXT_WELCOME ${LANG_SPANISH} "Este asistente instala ${PRODUCT} ${VERSION} en tu OBS Studio:$\r$\n$\r$\n• Clips virales automáticos con IA (subtítulos, cortes, efectos y sonidos).$\r$\n• Producción en vivo: intro, transiciones, memes y sonidos dentro de la grabación; marco vertical 9:16.$\r$\n• Render PRO, control de espacio y OBS invisible en sus propias capturas.$\r$\n• Panel del Creador, gestos con la cámara y JARVIS AI.$\r$\n$\r$\nNo cambia tus escenas, perfiles ni grabaciones. Cierra OBS Studio antes de continuar."
LangString TXT_WELCOME ${LANG_ENGLISH} "This wizard installs ${PRODUCT} ${VERSION} into OBS Studio:$\r$\n$\r$\n• Automatic AI viral clips (captions, cuts, effects and sounds).$\r$\n• Live production: intro, transitions, memes and sounds inside the recording; 9:16 vertical frame.$\r$\n• Render PRO, disk space control and OBS hidden from its own captures.$\r$\n• Creator Panel, camera gestures and JARVIS AI.$\r$\n$\r$\nYour scenes, profiles and recordings are not changed. Close OBS Studio before continuing."
LangString TXT_RUN_OBS ${LANG_SPANISH} "Abrir OBS Studio"
LangString TXT_RUN_OBS ${LANG_ENGLISH} "Open OBS Studio"
LangString TXT_README ${LANG_SPANISH} "Ver primeros pasos (LEEME)"
LangString TXT_README ${LANG_ENGLISH} "Show getting started (LEEME)"
LangString TXT_OBS_OPEN ${LANG_SPANISH} "OBS Studio está abierto. Ciérralo y pulsa Reintentar (o Cancelar para salir)."
LangString TXT_OBS_OPEN ${LANG_ENGLISH} "OBS Studio is running. Close it and press Retry (or Cancel to exit)."
LangString TXT_NO_OBS ${LANG_SPANISH} "No se encontró OBS Studio instalado en este equipo. ${PRODUCT} se instalará igualmente y funcionará cuando instales OBS Studio 30 o posterior. ¿Continuar?"
LangString TXT_NO_OBS ${LANG_ENGLISH} "OBS Studio was not found on this computer. ${PRODUCT} will be installed anyway and will work once you install OBS Studio 30 or later. Continue?"
LangString TXT_64 ${LANG_SPANISH} "${PRODUCT} necesita Windows de 64 bits."
LangString TXT_64 ${LANG_ENGLISH} "${PRODUCT} requires 64-bit Windows."
LangString TXT_SPACE ${LANG_SPANISH} "Hacen falta unos 2 GB libres en el disco del sistema (instalación y clips). ¿Continuar de todos modos?"
LangString TXT_SPACE ${LANG_ENGLISH} "About 2 GB of free space is needed on the system drive (install and clips). Continue anyway?"

Var ObsDir

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "$(TXT_64)"
    Abort
  ${EndIf}
  SetRegView 64
  !insertmacro MUI_LANGDLL_DISPLAY
FunctionEnd

; OBS no puede estar abierto (bloquea el plugin)
Function CheckObsClosed
  retry:
  nsExec::ExecToStack 'cmd /c tasklist /FI "IMAGENAME eq obs64.exe" /NH'
  Pop $0
  Pop $1
  ${StrStr} $2 $1 "obs64.exe"
  ${If} $2 != ""
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "$(TXT_OBS_OPEN)" IDRETRY retry
    Abort
  ${EndIf}
FunctionEnd

Function RunObs
  ${If} $ObsDir != ""
  ${AndIf} ${FileExists} "$ObsDir\bin\64bit\obs64.exe"
    ; OBS debe arrancar con su carpeta bin\64bit como carpeta de trabajo (si no: «Failed to find locale/en-US.ini»).
    ; Un acceso directo guarda esa carpeta, y abrirlo con el Explorador lo lanza sin privilegios de administrador.
    SetOutPath "$ObsDir\bin\64bit"
    CreateShortcut "$TEMP\AIVC-abrir-OBS.lnk" "$ObsDir\bin\64bit\obs64.exe"
    Exec '"$WINDIR\explorer.exe" "$TEMP\AIVC-abrir-OBS.lnk"'
  ${EndIf}
FunctionEnd

Section "PRO para OBS Studio" SecMain
  SectionIn RO
  Call CheckObsClosed
  ReadRegStr $ObsDir HKLM "SOFTWARE\OBS Studio" ""
  ${If} $ObsDir == ""
    MessageBox MB_YESNO|MB_ICONQUESTION "$(TXT_NO_OBS)" IDYES +2
    Abort
  ${EndIf}
  ${GetRoot} "$LOCALAPPDATA" $3
  ${DriveSpace} "$3\" "/D=F /S=M" $4
  ${If} $4 < 2048
    MessageBox MB_YESNO|MB_ICONEXCLAMATION "$(TXT_SPACE)" IDYES +2
    Abort
  ${EndIf}

  ; procesos de una versión anterior (solo los de PRO para OBS Studio)
  nsExec::Exec 'taskkill /F /IM aivc-studio.exe'
  nsExec::Exec 'taskkill /F /IM aivc-vision.exe'
  nsExec::Exec 'taskkill /F /IM aivc-dragtile.exe'
  Sleep 800

  ; --- motor, panel, visión y JARVIS AI (carpeta del usuario: el motor escribe junto a sí) ---
  SetShellVarContext current
  SetOutPath "$INSTDIR"
  File /r "root/engine/*.*"
  File "root/LEEME.txt"
  File "root/TERCEROS.txt"
  File "root/LICENCIA.txt"

  ; --- plugin de OBS (ProgramData, para todos los usuarios) ---
  SetShellVarContext all
  ; formato nuevo (OBS 33 o posterior)
  SetOutPath "$APPDATA\obs-studio\plugins\${PLUGIN}"
  File "root/plugin/ai-viral-clips.dll"
  File "root/plugin/LICENSE"
  ; formato bin\64bit (OBS 30–32; OBS 33 lo omite si ya cargó el de arriba)
  SetOutPath "$APPDATA\obs-studio\plugins\${PLUGIN}\bin\64bit"
  File "root/plugin/ai-viral-clips.dll"
  SetOutPath "$APPDATA\obs-studio\plugins\${PLUGIN}\data"
  File /r "root/plugin/data/*.*"

  ; copias antiguas instaladas a mano en la carpeta de OBS (solo las de este plugin)
  ${If} $ObsDir != ""
    Delete "$ObsDir\obs-plugins\64bit\ai-viral-clips.dll"
    RMDir /r "$ObsDir\data\obs-plugins\ai-viral-clips"
  ${EndIf}

  ; --- desinstalador y registro ---
  SetOutPath "$APPDATA\AIViralClips"
  WriteUninstaller "$APPDATA\AIViralClips\Desinstalar PRO para OBS Studio.exe"
  File "aivc.ico"
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayName" "${PRODUCT}"
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNINST_KEY}" "Publisher" "${PUBLISHER}"
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayIcon" "$APPDATA\AIViralClips\aivc.ico"
  WriteRegStr HKLM "${UNINST_KEY}" "UninstallString" '"$APPDATA\AIViralClips\Desinstalar PRO para OBS Studio.exe"'
  WriteRegStr HKLM "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegDWORD HKLM "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINST_KEY}" "NoRepair" 1
  ${GetSize} "$INSTDIR" "/S=0K" $5 $6 $7
  WriteRegDWORD HKLM "${UNINST_KEY}" "EstimatedSize" $5
  SetShellVarContext current
  WriteRegStr HKCU "Software\AIViralClips" "EngineDir" "$INSTDIR"
  WriteRegStr HKCU "Software\AIViralClips" "Version" "${VERSION}"

  ; --- menú Inicio ---
  ; versiones anteriores se llamaban «AI Viral Clips»: quitar sus accesos y su desinstalador viejo
  Delete "$APPDATA\AIViralClips\Desinstalar AI Viral Clips.exe"
  RMDir /r "$SMPROGRAMS\AI Viral Clips"
  CreateDirectory "$SMPROGRAMS\PRO para OBS Studio"
  CreateDirectory "$VIDEOS\AIViralClips\clips"
  CreateShortcut "$SMPROGRAMS\PRO para OBS Studio\Carpeta de clips.lnk" "$VIDEOS\AIViralClips\clips"
  CreateShortcut "$SMPROGRAMS\PRO para OBS Studio\Primeros pasos.lnk" "$INSTDIR\LEEME.txt"
  SetShellVarContext all
  CreateShortcut "$SMPROGRAMS\PRO para OBS Studio\Desinstalar PRO para OBS Studio.lnk" "$APPDATA\AIViralClips\Desinstalar PRO para OBS Studio.exe"
  SetShellVarContext current
SectionEnd

Function un.onInit
  SetRegView 64
FunctionEnd

Section "Uninstall"
  nsExec::ExecToStack 'cmd /c tasklist /FI "IMAGENAME eq obs64.exe" /NH'
  Pop $0
  Pop $1
  ${UnStrStr} $2 $1 "obs64.exe"
  ${If} $2 != ""
    MessageBox MB_OK|MB_ICONEXCLAMATION "$(TXT_OBS_OPEN)"
    Abort
  ${EndIf}
  nsExec::Exec 'taskkill /F /IM aivc-studio.exe'
  nsExec::Exec 'taskkill /F /IM aivc-vision.exe'
  nsExec::Exec 'taskkill /F /IM aivc-engine.exe'
  nsExec::Exec 'taskkill /F /IM aivc-dragtile.exe'
  Sleep 800
  SetShellVarContext current
  ReadRegStr $3 HKCU "Software\AIViralClips" "EngineDir"
  ${If} $3 == ""
    StrCpy $3 "$LOCALAPPDATA\AIViralClips\engine"
  ${EndIf}
  ; solo la carpeta del programa: los clips, la biblioteca y los ajustes se conservan
  RMDir /r "$3"
  DeleteRegKey HKCU "Software\AIViralClips"
  Delete "$SMPROGRAMS\PRO para OBS Studio\Carpeta de clips.lnk"
  Delete "$SMPROGRAMS\PRO para OBS Studio\Primeros pasos.lnk"
  SetShellVarContext all
  RMDir /r "$APPDATA\obs-studio\plugins\${PLUGIN}"
  Delete "$SMPROGRAMS\PRO para OBS Studio\Desinstalar PRO para OBS Studio.lnk"
  RMDir "$SMPROGRAMS\PRO para OBS Studio"
  SetShellVarContext current
  RMDir "$SMPROGRAMS\PRO para OBS Studio"
  SetShellVarContext all
  Delete "$APPDATA\AIViralClips\aivc.ico"
  Delete "$APPDATA\AIViralClips\Desinstalar PRO para OBS Studio.exe"
  RMDir "$APPDATA\AIViralClips"
  DeleteRegKey HKLM "${UNINST_KEY}"
SectionEnd
