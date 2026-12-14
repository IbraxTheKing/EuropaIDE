cmake_minimum_required(VERSION 3.28)

# Version du logiciel. En CI, elle vient du tag de la release
# (-DEUROPA_VERSION=0.2.0, v27.1.0.2, 0.3.0-beta…). Format stable prévu :
# (dizaine de l'année).(grosse fonctionnalité).(petite fonctionnalité).(correctif/sécurité),
# ex. 27.1.0.2. Le « v » initial est ignoré ; un suffixe « -xxx » est gardé
# dans les noms affichés et les noms de paquets.
set(EUROPA_VERSION "" CACHE STRING "Version du logiciel (ex. 27.1.0.2) ; vide : 0.1.0")
string(REGEX REPLACE "^[vV]" "" EUROPA_VERSION_FULL "${EUROPA_VERSION}")
if(EUROPA_VERSION_FULL STREQUAL "")
  set(EUROPA_VERSION_FULL 0.1.0)
endif()
if(NOT EUROPA_VERSION_FULL MATCHES "^([0-9]+(\\.[0-9]+)?(\\.[0-9]+)?(\\.[0-9]+)?)(-[0-9A-Za-z.]+)?$")
  message(FATAL_ERROR
    "EUROPA_VERSION invalide : « ${EUROPA_VERSION} ». Attendu : 1 à 4 nombres séparés "
    "par des points, éventuellement précédés de v et suivis de -suffixe (ex. 27.1.0.2, v0.2.0, 0.3.0-beta).")
endif()
set(EUROPA_VERSION_NUMBER "${CMAKE_MATCH_1}")

project(EuropaIDE
  VERSION ${EUROPA_VERSION_NUMBER}
  DESCRIPTION "IDE natif, multiplateforme et modulaire"
  LANGUAGES C CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(EuropaOptions)
include(EuropaWarnings)
include(EuropaSanitizers)
include(EuropaAddLibrary)
include(EuropaEdition)
include(EuropaInstallLayout)

find_package(nlohmann_json 3.11 CONFIG REQUIRED)

if(EUROPA_BUILD_TESTS)
  enable_testing()
  find_package(Catch2 3 CONFIG REQUIRED)
  include(Catch)
endif()

add_subdirectory(core)
add_subdirectory(sdk)

if(EUROPA_BUILD_MODS)
  add_subdirectory(mods)
  europa_check_edition_mods()
endif()

if(EUROPA_BUILD_SHELL)
  add_subdirectory(shell)
endif()

include(EuropaPackaging)
