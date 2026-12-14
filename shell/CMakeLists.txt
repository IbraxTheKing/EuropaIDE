# Shell d'interface en Rust (crate europa-shell), construit par Corrosion
# et lie aux bibliotheques C++ statiques du Core. L'interface utilise NativeUI,
# sous-module git dans external/nativeui.
if(NOT EXISTS ${PROJECT_SOURCE_DIR}/external/nativeui/crates/nativeui/Cargo.toml)
  message(FATAL_ERROR
    "NativeUI absent : lancez `git submodule update --init` "
    "(ou configurez avec -DEUROPA_BUILD_SHELL=OFF pour ne construire que le Core).")
endif()
# Rust compile pour la cible 64 bits de l'hôte : un Core en 32 bits (console
# « x86 » de Visual Studio) ne se lierait pas au shell.
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR
    "Le shell exige un compilateur 64 bits, or CMake utilise ${CMAKE_CXX_COMPILER} (32 bits). "
    "Sous Windows : ouvrez « x64 Native Tools Command Prompt for VS », supprimez le dossier "
    "de build, puis relancez cmake --preset windows-msvc.")
endif()

include(FetchContent)
FetchContent_Declare(Corrosion
  GIT_REPOSITORY https://github.com/corrosion-rs/corrosion.git
  GIT_TAG        v0.6.1)
FetchContent_MakeAvailable(Corrosion)

corrosion_import_crate(MANIFEST_PATH ${CMAKE_CURRENT_SOURCE_DIR}/Cargo.toml CRATES europa-shell)
# Version affichée par le shell (build.rs la lit ; défaut : celle de Cargo.toml).
corrosion_set_env_vars(europa-shell "EUROPA_VERSION=${EUROPA_VERSION_FULL}")
# Corrosion ne suit pas les dependances transitives des bibliotheques
# statiques : on les liste dans l'ordre de liaison (du haut vers le bas).
corrosion_link_libraries(europa-shell
  europa::capi europa::mods europa::rpc europa::process europa::text europa::events europa::async europa::base)

# Les Mods officiels sont construits avec le shell (build/<preset>/mods).
if(TARGET europa_mods_all)
  add_dependencies(cargo-build_europa-shell europa_mods_all)
endif()

# Windows : la DLL d'amorcage du Windows App Runtime doit etre a cote de l'exe
# (europa-shell est une cible importee : la commande s'accroche a la cible cargo).
if(WIN32)
  add_custom_command(TARGET _cargo-build_europa-shell POST_BUILD
    COMMAND ${CMAKE_COMMAND} -DSEARCH_DIR=${CMAKE_BINARY_DIR}/cargo
            -DDEST_DIR=$<TARGET_FILE_DIR:europa-shell>
            -P ${PROJECT_SOURCE_DIR}/cmake/EuropaCopyWinAppSdkBootstrap.cmake
    VERBATIM)
endif()

# Le Core instrumente par les sanitizers doit etre lie avec leurs runtimes.
if(EUROPA_SANITIZERS AND NOT MSVC)
  list(JOIN EUROPA_SANITIZERS "," _europa_san)
  corrosion_add_target_rustflags(europa-shell "-Clink-arg=-fsanitize=${_europa_san}")
endif()

if(EUROPA_BUILD_TESTS)
  add_test(NAME shell.selftest COMMAND $<TARGET_FILE:europa-shell> --selftest)
  # Tests Rust du shell (sans affichage : backend NativeUI enregistreur).
  # build.rs lie le Core quand EUROPA_CORE_LINK est defini (dossiers des
  # bibliotheques statiques, dans l'ordre de liaison).
  # Core instrumente : runtimes des sanitizers, et bibliotheques par defaut
  # de l'editeur de liens (comme Corrosion) sans quoi gcc ne les ajoute pas.
  set(_europa_link_args "")
  set(_europa_rustflags "")
  if(EUROPA_SANITIZERS AND NOT MSVC)
    set(_europa_link_args "-fsanitize=${_europa_san}")
    set(_europa_rustflags "-Cdefault-linker-libraries=yes")
  endif()
  add_test(NAME shell.unit
    COMMAND ${CMAKE_COMMAND} -E env
            "EUROPA_CORE_LINK_ARGS=${_europa_link_args}"
            "RUSTFLAGS=${_europa_rustflags}"
            "EUROPA_CORE_LINK=$<TARGET_FILE:europa_capi>|$<TARGET_FILE:europa_mods>|$<TARGET_FILE:europa_rpc>|$<TARGET_FILE:europa_process>|$<TARGET_FILE:europa_text>|$<TARGET_FILE:europa_events>|$<TARGET_FILE:europa_async>|$<TARGET_FILE:europa_base>"
            ${Rust_CARGO_CACHED} test --quiet
            --manifest-path ${CMAKE_CURRENT_SOURCE_DIR}/Cargo.toml
            --target-dir ${CMAKE_CURRENT_BINARY_DIR}/cargo-test)
endif()
