# Mod Intelligence (com.europaide.intelligence)
add_library(europa_mod_intelligence_model STATIC src/ai_model.cpp src/codedoc.cpp)
target_include_directories(europa_mod_intelligence_model PUBLIC src)
target_link_libraries(europa_mod_intelligence_model PUBLIC europa::base europa::process)
target_compile_features(europa_mod_intelligence_model PUBLIC cxx_std_23)
europa_apply_warnings(europa_mod_intelligence_model)

europa_add_mod(europa-mod-intelligence
  ID      com.europaide.intelligence
  SOURCES src/main.cpp
  LIBS    europa_mod_intelligence_model europa::process)

if(EUROPA_BUILD_TESTS)
  add_executable(europa_mod_intelligence_fake_curl tests/fake_curl.cpp)
  target_compile_features(europa_mod_intelligence_fake_curl PRIVATE cxx_std_23)
  add_executable(europa_mod_intelligence_tests tests/ai_model_tests.cpp tests/codedoc_tests.cpp tests/ai_mod_tests.cpp)
  target_link_libraries(europa_mod_intelligence_tests PRIVATE europa_mod_intelligence_model europa::mods Catch2::Catch2WithMain)
  europa_apply_warnings(europa_mod_intelligence_tests)
  add_dependencies(europa_mod_intelligence_tests europa-mod-intelligence europa_mod_intelligence_fake_curl)
  target_compile_definitions(europa_mod_intelligence_tests PRIVATE EUROPA_MODS_BUILD_DIR="${CMAKE_BINARY_DIR}/mods"
    EUROPA_FAKE_CURL="$<TARGET_FILE:europa_mod_intelligence_fake_curl>"
    EUROPA_INTELLIGENCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
  catch_discover_tests(europa_mod_intelligence_tests TEST_PREFIX "mod.intelligence." DISCOVERY_MODE PRE_TEST)
endif()
