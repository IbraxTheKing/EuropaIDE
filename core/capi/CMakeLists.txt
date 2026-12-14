europa_add_library(capi
  SOURCES src/europa_core.cpp
  DEPS    europa::base europa::async europa::events europa::text europa::mods
  TESTS   tests/capi_tests.cpp)

target_compile_definitions(europa_capi PRIVATE EUROPA_VERSION_STRING="${EUROPA_VERSION_FULL}")
