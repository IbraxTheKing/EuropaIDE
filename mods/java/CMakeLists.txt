# Mod Java et Kotlin (com.europaide.java)
add_library(europa_mod_java_lib STATIC src/java_setup.cpp src/build_tools.cpp src/codegen.cpp src/uml.cpp src/generate.cpp src/uml_editor.cpp)
target_include_directories(europa_mod_java_lib PUBLIC src)
target_link_libraries(europa_mod_java_lib PUBLIC europa::base europa::process europa::modsdk)
target_compile_features(europa_mod_java_lib PUBLIC cxx_std_23)
europa_apply_warnings(europa_mod_java_lib)

europa_add_mod(europa-mod-java
  ID      com.europaide.java
  SOURCES src/main.cpp src/dap_bridge.cpp
  LIBS    europa_mod_java_lib europa::process)
if(WIN32)
  target_link_libraries(europa-mod-java PRIVATE ws2_32)
endif()

if(EUROPA_BUILD_TESTS)
  add_executable(europa_mod_java_tests tests/java_setup_tests.cpp tests/build_tools_tests.cpp tests/codegen_tests.cpp tests/uml_tests.cpp tests/generate_tests.cpp tests/uml_editor_tests.cpp)
  target_link_libraries(europa_mod_java_tests PRIVATE europa_mod_java_lib Catch2::Catch2WithMain)
  europa_apply_warnings(europa_mod_java_tests)
  catch_discover_tests(europa_mod_java_tests TEST_PREFIX "mod.java." DISCOVERY_MODE PRE_TEST)
endif()
