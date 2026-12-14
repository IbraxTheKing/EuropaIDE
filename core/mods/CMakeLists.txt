europa_add_library(mods
  SOURCES src/manifest.cpp src/semver.cpp src/when.cpp src/settings.cpp src/tasks.cpp src/files.cpp src/host.cpp src/lsp_session.cpp src/dap_session.cpp
  DEPS    europa::base europa::process europa::rpc
  TESTS   tests/manifest_tests.cpp tests/host_tests.cpp tests/lsp_tests.cpp tests/contract_tests.cpp tests/tasks_tests.cpp tests/files_tests.cpp)

if(EUROPA_BUILD_TESTS)
  # Mod de test : repond aux commandes, publie une vue, peut planter.
  add_executable(europa_mods_test_mod tests/test_mod.cpp)
  target_link_libraries(europa_mods_test_mod PRIVATE europa::rpc)
  europa_apply_warnings(europa_mods_test_mod)
  add_executable(europa_mods_test_lsp tests/test_lsp_server.cpp)
  target_link_libraries(europa_mods_test_lsp PRIVATE europa::rpc)
  europa_apply_warnings(europa_mods_test_lsp)
  add_executable(europa_mods_test_dap tests/test_dap_adapter.cpp)
  target_link_libraries(europa_mods_test_dap PRIVATE europa::rpc)
  europa_apply_warnings(europa_mods_test_dap)
  add_executable(europa_mods_test_task tests/test_task.cpp)
  europa_apply_warnings(europa_mods_test_task)
  add_dependencies(europa_mods_tests europa_mods_test_mod europa_mods_test_lsp europa_mods_test_dap europa_mods_test_task)
  target_compile_definitions(europa_mods_tests PRIVATE
    EUROPA_TEST_MOD="$<TARGET_FILE:europa_mods_test_mod>"
    EUROPA_TEST_LSP="$<TARGET_FILE:europa_mods_test_lsp>"
    EUROPA_TEST_DAP="$<TARGET_FILE:europa_mods_test_dap>"
    EUROPA_TEST_TASK="$<TARGET_FILE:europa_mods_test_task>")
endif()
