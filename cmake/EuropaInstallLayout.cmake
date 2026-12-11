# Disposition de l'installation (cmake --install, paquets CPack).
#
# Le shell cherche ses Mods dans mods/ a cote de son executable ou dans le
# dossier parent, et lit mods/edition.json (nom de l'edition) :
#
#   Windows : <racine>/bin/europa-shell.exe, <racine>/mods/<id>/...
#   Linux   : <prefixe>/lib/europaide-<edition>/{bin,mods},
#             <prefixe>/bin/europaide-<edition> (lien symbolique),
#             <prefixe>/share/applications/<...>.desktop
#   macOS   : EuropaIDE <Edition>.app/Contents/MacOS/europa-shell,
#             EuropaIDE <Edition>.app/Contents/mods/<id>/...

if(APPLE)
  set(EUROPA_BUNDLE_NAME "${EUROPA_EDITION_NAME}.app")
  set(EUROPA_INSTALL_BINDIR "${EUROPA_BUNDLE_NAME}/Contents/MacOS")
  set(EUROPA_INSTALL_MODSDIR "${EUROPA_BUNDLE_NAME}/Contents/mods")
elseif(WIN32)
  set(EUROPA_INSTALL_BINDIR "bin")
  set(EUROPA_INSTALL_MODSDIR "mods")
else()
  set(EUROPA_INSTALL_APPDIR "lib/europaide-${EUROPA_EDITION_SLUG}")
  set(EUROPA_INSTALL_BINDIR "${EUROPA_INSTALL_APPDIR}/bin")
  set(EUROPA_INSTALL_MODSDIR "${EUROPA_INSTALL_APPDIR}/mods")
endif()

# DLL du runtime MSVC (vcruntime, msvcp...), copiees a cote de chaque
# executable : le shell Rust et les Mods utilisent tous la CRT /MD.
set(EUROPA_MSVC_RUNTIME_DLLS "")
if(MSVC)
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
  set(CMAKE_INSTALL_UCRT_LIBRARIES FALSE)  # UCRT : fournie par Windows 10+
  include(InstallRequiredSystemLibraries)
  set(EUROPA_MSVC_RUNTIME_DLLS ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})
endif()
