# Mod Git (com.europaide.git)
add_library(europa_mod_git_model STATIC src/git_model.cpp)
target_include_directories(europa_mod_git_model PUBLIC src)
target_link_libraries(europa_mod_git_model PUBLIC europa::base)
target_compile_features(europa_mod_git_model PUBLIC cxx_std_23)
europa_apply_warnings(europa_mod_git_model)

europa_add_mod(europa-mod-git
  ID      com.europaide.git
  SOURCES src/main.cpp
  LIBS    europa_mod_git_model europa::process)

if(EUROPA_BUILD_TESTS)
  add_executable(europa_mod_git_tests tests/git_model_tests.cpp tests/git_mod_tests.cpp)
  target_link_libraries(europa_mod_git_tests PRIVATE europa_mod_git_model europa::mods Catch2::Catch2WithMain)
  europa_apply_warnings(europa_mod_git_tests)
  add_dependencies(europa_mod_git_tests europa-mod-git)
  target_compile_definitions(europa_mod_git_tests PRIVATE EUROPA_MODS_BUILD_DIR="${CMAKE_BINARY_DIR}/mods")
  catch_discover_tests(europa_mod_git_tests TEST_PREFIX "mod.git." DISCOVERY_MODE PRE_TEST)
endif()
