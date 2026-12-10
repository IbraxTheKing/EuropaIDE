option(EUROPA_BUILD_TESTS "Construire les tests unitaires" ON)
option(EUROPA_BUILD_SHELL "Construire le shell Rust (necessite cargo)" ON)
option(EUROPA_BUILD_MODS "Construire les Mods officiels (Git, Docker, Web, Intelligence)" ON)
option(EUROPA_WARNINGS_AS_ERRORS "Traiter les avertissements comme des erreurs" OFF)
set(EUROPA_SANITIZERS "" CACHE STRING "Sanitizers a activer, separes par ';' (address;undefined;thread)")

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Type de build" FORCE)
endif()

set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)  # en-tetes classiques, pas de modules C++20 en phase 1
