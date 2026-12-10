find_package(Threads REQUIRED)

if(WIN32)
  set(_europa_process_impl src/process_win.cpp)
else()
  set(_europa_process_impl src/process_posix.cpp)
endif()

europa_add_library(process
  SOURCES src/process_common.cpp ${_europa_process_impl}
  DEPS    europa::base Threads::Threads
  TESTS   tests/process_tests.cpp)

if(EUROPA_BUILD_TESTS)
  # Enfant de test portable : echo de stdin, message sur stderr, code de sortie.
  add_executable(europa_process_test_child tests/test_child.cpp)
  target_compile_features(europa_process_test_child PRIVATE cxx_std_23)
  europa_apply_warnings(europa_process_test_child)
  add_dependencies(europa_process_tests europa_process_test_child)
  target_compile_definitions(europa_process_tests PRIVATE
    EUROPA_TEST_CHILD="$<TARGET_FILE:europa_process_test_child>")
endif()
