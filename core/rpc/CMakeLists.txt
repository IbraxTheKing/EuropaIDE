europa_add_library(rpc
  SOURCES src/framing.cpp src/peer.cpp src/child_connection.cpp src/stdio.cpp
  DEPS    europa::base europa::process
  TESTS   tests/framing_tests.cpp tests/peer_tests.cpp tests/child_connection_tests.cpp)

if(EUROPA_BUILD_TESTS)
  # Serveur JSON-RPC de test, construit avec la bibliotheque elle-meme.
  add_executable(europa_rpc_test_server tests/test_server.cpp)
  target_link_libraries(europa_rpc_test_server PRIVATE europa::rpc)
  europa_apply_warnings(europa_rpc_test_server)
  add_dependencies(europa_rpc_tests europa_rpc_test_server)
  target_compile_definitions(europa_rpc_tests PRIVATE
    EUROPA_TEST_SERVER="$<TARGET_FILE:europa_rpc_test_server>")
endif()
