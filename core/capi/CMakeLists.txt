europa_add_library(capi
  SOURCES src/europa_core.cpp
  DEPS    europa::base europa::async europa::events europa::text
  TESTS   tests/capi_tests.cpp)

target_compile_definitions(europa_capi PRIVATE EUROPA_VERSION_STRING="${PROJECT_VERSION}")
