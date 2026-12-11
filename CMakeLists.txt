cmake_minimum_required(VERSION 3.28)

project(EuropaIDE
  VERSION 0.1.0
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
