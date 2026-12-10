europa_add_library(base
  SOURCES src/error.cpp src/version.cpp src/log.cpp
  DEPS    nlohmann_json::nlohmann_json
  TESTS   tests/error_tests.cpp tests/version_tests.cpp tests/log_tests.cpp)
