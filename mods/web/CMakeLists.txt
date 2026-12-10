# Mod HTML, CSS et JSON (com.europaide.web)
add_library(europa_mod_web_setup STATIC src/web_setup.cpp)
target_include_directories(europa_mod_web_setup PUBLIC src)
target_link_libraries(europa_mod_web_setup PUBLIC europa::base europa::process)
target_compile_features(europa_mod_web_setup PUBLIC cxx_std_23)
europa_apply_warnings(europa_mod_web_setup)

europa_add_mod(europa-mod-web
  ID      com.europaide.web
  SOURCES src/main.cpp
  LIBS    europa_mod_web_setup europa::process)

# Schemas des manifestes, pour valider mod.json et *.edition.json dans l'IDE.
add_custom_command(TARGET europa-mod-web POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${PROJECT_SOURCE_DIR}/docs/mods/schemas
          ${CMAKE_BINARY_DIR}/mods/com.europaide.web/resources/schemas
  VERBATIM)

if(EUROPA_BUILD_TESTS)
  add_executable(europa_mod_web_tests tests/web_setup_tests.cpp)
  target_link_libraries(europa_mod_web_tests PRIVATE europa_mod_web_setup Catch2::Catch2WithMain)
  europa_apply_warnings(europa_mod_web_tests)
  catch_discover_tests(europa_mod_web_tests TEST_PREFIX "mod.web." DISCOVERY_MODE PRE_TEST)
endif()
