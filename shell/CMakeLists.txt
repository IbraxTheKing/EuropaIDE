# Shell d'interface en Rust (crate europa-shell), construit par Corrosion
# et lie aux bibliotheques C++ statiques du Core.
include(FetchContent)
FetchContent_Declare(Corrosion
  GIT_REPOSITORY https://github.com/corrosion-rs/corrosion.git
  GIT_TAG        v0.6.1)
FetchContent_MakeAvailable(Corrosion)

corrosion_import_crate(MANIFEST_PATH ${CMAKE_CURRENT_SOURCE_DIR}/Cargo.toml CRATES europa-shell)
# Corrosion ne suit pas les dependances transitives des bibliotheques
# statiques : on les liste dans l'ordre de liaison (du haut vers le bas).
corrosion_link_libraries(europa-shell
  europa::capi europa::events europa::async europa::base)

# Le Core instrumente par les sanitizers doit etre lie avec leurs runtimes.
if(EUROPA_SANITIZERS AND NOT MSVC)
  list(JOIN EUROPA_SANITIZERS "," _europa_san)
  corrosion_add_target_rustflags(europa-shell "-Clink-arg=-fsanitize=${_europa_san}")
endif()

if(EUROPA_BUILD_TESTS)
  add_test(NAME shell.selftest COMMAND $<TARGET_FILE:europa-shell> --selftest)
endif()
