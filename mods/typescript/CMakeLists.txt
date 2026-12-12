# Mod JavaScript et TypeScript (com.europaide.typescript)
add_library(europa_mod_typescript_lib STATIC src/ts_setup.cpp)
target_include_directories(europa_mod_typescript_lib PUBLIC src)
target_link_libraries(europa_mod_typescript_lib PUBLIC europa::base)
target_compile_features(europa_mod_typescript_lib PUBLIC cxx_std_23)
europa_apply_warnings(europa_mod_typescript_lib)

europa_add_mod(europa-mod-typescript
  ID      com.europaide.typescript
  SOURCES src/main.cpp
  LIBS    europa_mod_typescript_lib europa_mod_node europa::process)

if(EUROPA_BUILD_TESTS)
  add_executable(europa_mod_typescript_tests tests/ts_setup_tests.cpp)
  target_link_libraries(europa_mod_typescript_tests PRIVATE europa_mod_typescript_lib Catch2::Catch2WithMain)
  europa_apply_warnings(europa_mod_typescript_tests)
  catch_discover_tests(europa_mod_typescript_tests TEST_PREFIX "mod.typescript." DISCOVERY_MODE PRE_TEST)
endif()
