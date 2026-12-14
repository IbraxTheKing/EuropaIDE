# Installation du shell et paquets CPack de l'edition choisie (EUROPA_EDITION).
#
#   cmake --preset linux-release -DEUROPA_EDITION=core
#   cmake --build --preset linux-release
#   cpack --preset linux-release      (ou : cd build/linux-release && cpack)
#
# Paquets : ZIP et installateur NSIS (Windows), .tar.gz et .deb (Linux),
# .dmg contenant l'application (macOS).

# Mods : mod.json de l'edition, lu par le shell.
install(FILES ${CMAKE_BINARY_DIR}/mods/edition.json DESTINATION ${EUROPA_INSTALL_MODSDIR})

if(TARGET europa-shell)
  install(PROGRAMS $<TARGET_FILE:europa-shell> DESTINATION ${EUROPA_INSTALL_BINDIR})
  # Polices communes a tous les OS (Inter, JetBrains Mono, licence OFL) :
  # a cote de l'executable (WinUI les charge par ms-appx:///fonts/...).
  install(DIRECTORY ${PROJECT_SOURCE_DIR}/shell/fonts/ DESTINATION ${EUROPA_INSTALL_BINDIR}/fonts)
  if(WIN32)
    # Copiee a cote de l'exe par cmake/EuropaCopyWinAppSdkBootstrap.cmake.
    install(FILES $<TARGET_FILE_DIR:europa-shell>/Microsoft.WindowsAppRuntime.Bootstrap.dll
      DESTINATION ${EUROPA_INSTALL_BINDIR})
  endif()
endif()
if(EUROPA_MSVC_RUNTIME_DLLS)
  install(FILES ${EUROPA_MSVC_RUNTIME_DLLS} DESTINATION ${EUROPA_INSTALL_BINDIR})
endif()

string(SUBSTRING "${EUROPA_EDITION_SLUG}" 0 1 _first)
string(SUBSTRING "${EUROPA_EDITION_SLUG}" 1 -1 _rest)
string(TOUPPER "${_first}" _first)
set(_edition_label "${_first}${_rest}")  # Core, Cafe, Dev

if(APPLE)
  set(EUROPA_BUNDLE_ID "org.europaide.EuropaIDE.${EUROPA_EDITION_SLUG}")
  # macOS : version courte en 3 nombres (27.1.0), version complète à part.
  set(EUROPA_VERSION_SHORT "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}.${PROJECT_VERSION_PATCH}")
  string(REGEX REPLACE "\\.$" ".0" EUROPA_VERSION_SHORT "${EUROPA_VERSION_SHORT}")
  string(REGEX REPLACE "\\.\\." ".0." EUROPA_VERSION_SHORT "${EUROPA_VERSION_SHORT}")
  configure_file(${PROJECT_SOURCE_DIR}/packaging/macos/Info.plist.in
    ${CMAKE_BINARY_DIR}/packaging/Info.plist @ONLY)
  install(FILES ${CMAKE_BINARY_DIR}/packaging/Info.plist DESTINATION "${EUROPA_BUNDLE_NAME}/Contents")
elseif(UNIX)
  # Lanceur dans le PATH et entree dans le menu des applications.
  set(_launcher europaide-${EUROPA_EDITION_SLUG})
  file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/packaging)
  file(CREATE_LINK ../${EUROPA_INSTALL_BINDIR}/europa-shell
    ${CMAKE_BINARY_DIR}/packaging/${_launcher} SYMBOLIC)
  install(FILES ${CMAKE_BINARY_DIR}/packaging/${_launcher} DESTINATION bin)
  set(EUROPA_DESKTOP_EXEC ${_launcher})
  configure_file(${PROJECT_SOURCE_DIR}/packaging/linux/europaide.desktop.in
    ${CMAKE_BINARY_DIR}/packaging/org.europaide.EuropaIDE.${EUROPA_EDITION_SLUG}.desktop @ONLY)
  install(FILES ${CMAKE_BINARY_DIR}/packaging/org.europaide.EuropaIDE.${EUROPA_EDITION_SLUG}.desktop
    DESTINATION share/applications)
endif()

# Plateforme au format des manifestes : windows-x64, linux-arm64...
if(WIN32)
  set(_os windows)
elseif(APPLE)
  set(_os macos)
else()
  set(_os linux)
endif()
string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _arch)
if(_arch MATCHES "^(amd64|x86_64)$")
  set(_arch x64)
elseif(_arch MATCHES "^(arm64|aarch64)$")
  set(_arch arm64)
endif()
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
  list(JOIN CMAKE_OSX_ARCHITECTURES "-" _arch)
endif()

set(CPACK_PACKAGE_NAME "${EUROPA_EDITION_NAME}")
set(CPACK_PACKAGE_VENDOR "EuropaIDE")
set(CPACK_PACKAGE_CONTACT "EuropaIDE")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${PROJECT_DESCRIPTION}")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/IbraxTheKing/EuropaIDE")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_RESOURCE_FILE_LICENSE "${PROJECT_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGE_FILE_NAME "EuropaIDE-${_edition_label}-${EUROPA_VERSION_FULL}-${_os}-${_arch}")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "${EUROPA_EDITION_NAME}")
set(CPACK_PACKAGE_CHECKSUM SHA256)
# strip invaliderait la signature ad hoc des binaires arm64 de macOS.
if(NOT APPLE)
  set(CPACK_STRIP_FILES ON)
endif()
set(CPACK_VERBATIM_VARIABLES ON)

if(WIN32)
  set(CPACK_GENERATOR "ZIP;NSIS")
  set(CPACK_NSIS_PACKAGE_NAME "${EUROPA_EDITION_NAME}")
  set(CPACK_NSIS_DISPLAY_NAME "${EUROPA_EDITION_NAME}")
  set(CPACK_PACKAGE_EXECUTABLES "europa-shell;${EUROPA_EDITION_NAME}")
  set(CPACK_CREATE_DESKTOP_LINKS "europa-shell")
  set(CPACK_NSIS_INSTALLED_ICON_NAME "bin\\europa-shell.exe")
  set(CPACK_NSIS_MUI_FINISHPAGE_RUN "europa-shell.exe")
  set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
  # Deux editions peuvent etre installees cote a cote.
  set(CPACK_PACKAGE_INSTALL_REGISTRY_KEY "EuropaIDE-${_edition_label}")
elseif(APPLE)
  set(CPACK_GENERATOR "DragNDrop")
  set(CPACK_DMG_VOLUME_NAME "${EUROPA_EDITION_NAME}")
  set(CPACK_DMG_FORMAT "UDZO")
else()
  set(CPACK_GENERATOR "TGZ;DEB")
  set(CPACK_DEBIAN_PACKAGE_NAME "europaide-${EUROPA_EDITION_SLUG}")
  set(CPACK_DEBIAN_FILE_NAME "DEB-DEFAULT")
  set(CPACK_DEBIAN_PACKAGE_SECTION "devel")
  set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
  # Outils appeles par les Mods (Git, Docker...) : conseilles, pas exiges.
  set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "git")
  set(CPACK_DEBIAN_PACKAGE_SUGGESTS "docker.io | podman")
  # L'archive .tar.gz se decompresse ou l'on veut (bin/europaide-<edition>).
  set(CPACK_ARCHIVE_FILE_NAME "${CPACK_PACKAGE_FILE_NAME}")
endif()

configure_file(${PROJECT_SOURCE_DIR}/packaging/CPackProjectConfig.cmake.in
  ${CMAKE_BINARY_DIR}/packaging/CPackProjectConfig.cmake COPYONLY)
set(CPACK_PROJECT_CONFIG_FILE ${CMAKE_BINARY_DIR}/packaging/CPackProjectConfig.cmake)

include(CPack)
