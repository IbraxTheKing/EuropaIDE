# Mod Docker et Podman (com.europaide.docker)
add_library(europa_mod_docker_model STATIC src/docker_model.cpp)
target_include_directories(europa_mod_docker_model PUBLIC src)
target_link_libraries(europa_mod_docker_model PUBLIC europa::base)
target_compile_features(europa_mod_docker_model PUBLIC cxx_std_23)
europa_apply_warnings(europa_mod_docker_model)

europa_add_mod(europa-mod-docker
  ID      com.europaide.docker
  SOURCES src/main.cpp
  LIBS    europa_mod_docker_model europa::process)

if(EUROPA_BUILD_TESTS)
  add_executable(europa_mod_docker_fake tests/fake_docker.cpp)
  target_compile_features(europa_mod_docker_fake PRIVATE cxx_std_23)
  add_executable(europa_mod_docker_tests tests/docker_model_tests.cpp tests/docker_mod_tests.cpp)
  target_link_libraries(europa_mod_docker_tests PRIVATE europa_mod_docker_model europa::mods Catch2::Catch2WithMain)
  europa_apply_warnings(europa_mod_docker_tests)
  add_dependencies(europa_mod_docker_tests europa-mod-docker europa_mod_docker_fake)
  target_compile_definitions(europa_mod_docker_tests PRIVATE EUROPA_MODS_BUILD_DIR="${CMAKE_BINARY_DIR}/mods"
    EUROPA_FAKE_DOCKER="$<TARGET_FILE:europa_mod_docker_fake>")
  catch_discover_tests(europa_mod_docker_tests TEST_PREFIX "mod.docker." DISCOVERY_MODE PRE_TEST)
endif()
