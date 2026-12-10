# europa_add_library(<nom>
#   SOURCES <fichiers .cpp>
#   DEPS    <cibles publiques>
#   TESTS   <fichiers de tests Catch2>)
#
# Cree la bibliotheque statique europa_<nom>, son alias europa::<nom>,
# applique le standard C++23 et les avertissements, et enregistre les tests.
function(europa_add_library name)
  cmake_parse_arguments(ARG "" "" "SOURCES;DEPS;TESTS" ${ARGN})
  set(target europa_${name})

  add_library(${target} STATIC ${ARG_SOURCES})
  add_library(europa::${name} ALIAS ${target})
  target_include_directories(${target} PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
  target_compile_features(${target} PUBLIC cxx_std_23)
  set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
  if(ARG_DEPS)
    target_link_libraries(${target} PUBLIC ${ARG_DEPS})
  endif()
  europa_apply_warnings(${target})

  if(EUROPA_BUILD_TESTS AND ARG_TESTS)
    add_executable(${target}_tests ${ARG_TESTS})
    target_link_libraries(${target}_tests PRIVATE ${target} Catch2::Catch2WithMain)
    europa_apply_warnings(${target}_tests)
    catch_discover_tests(${target}_tests TEST_PREFIX "${name}." DISCOVERY_MODE PRE_TEST)
  endif()
endfunction()
