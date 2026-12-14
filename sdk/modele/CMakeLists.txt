# Modele de Mod (com.europaide.modele) : construit pour ses tests, dans aucune
# edition. Pour un nouveau Mod : copier ce dossier dans mods/<nom>/, changer
# l'identifiant, les commandes et l'executable, puis l'ajouter a
# mods/CMakeLists.txt et a une edition (editions/*.edition.json).
europa_add_mod(europa-mod-modele
  ID      com.europaide.modele
  SOURCES src/main.cpp)

if(EUROPA_BUILD_TESTS)
  add_executable(europa_mod_modele_tests tests/modele_tests.cpp)
  target_link_libraries(europa_mod_modele_tests PRIVATE europa::mods Catch2::Catch2WithMain)
  europa_apply_warnings(europa_mod_modele_tests)
  add_dependencies(europa_mod_modele_tests europa-mod-modele)
  target_compile_definitions(europa_mod_modele_tests PRIVATE EUROPA_MODS_BUILD_DIR="${CMAKE_BINARY_DIR}/mods")
  catch_discover_tests(europa_mod_modele_tests TEST_PREFIX "sdk.modele." DISCOVERY_MODE PRE_TEST)
endif()
