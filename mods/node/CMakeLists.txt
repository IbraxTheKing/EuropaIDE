# Node.js partage par les Mods web (bibliotheque, pas un Mod) : recherche,
# telechargement depuis nodejs.org et paquets npm.
add_library(europa_mod_node STATIC src/node_tools.cpp)
target_include_directories(europa_mod_node PUBLIC src)
target_link_libraries(europa_mod_node PUBLIC europa::base europa::process)
target_compile_features(europa_mod_node PUBLIC cxx_std_23)
europa_apply_warnings(europa_mod_node)

if(EUROPA_BUILD_TESTS)
  add_executable(europa_mod_node_tests tests/node_tools_tests.cpp)
  target_link_libraries(europa_mod_node_tests PRIVATE europa_mod_node Catch2::Catch2WithMain)
  europa_apply_warnings(europa_mod_node_tests)
  catch_discover_tests(europa_mod_node_tests TEST_PREFIX "mod.node." DISCOVERY_MODE PRE_TEST)
endif()
