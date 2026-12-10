europa_add_library(mods
  SOURCES src/manifest.cpp src/host.cpp
  DEPS    europa::base europa::process europa::rpc
  TESTS   tests/manifest_tests.cpp tests/host_tests.cpp)

if(EUROPA_BUILD_TESTS)
  # Mod de test : repond aux commandes, publie une vue, peut planter.
  add_executable(europa_mods_test_mod tests/test_mod.cpp)
  target_link_libraries(europa_mods_test_mod PRIVATE europa::rpc)
  europa_apply_warnings(europa_mods_test_mod)
  add_dependencies(europa_mods_tests europa_mods_test_mod)
  target_compile_definitions(europa_mods_tests PRIVATE
    EUROPA_TEST_MOD="$<TARGET_FILE:europa_mods_test_mod>")
endif()
