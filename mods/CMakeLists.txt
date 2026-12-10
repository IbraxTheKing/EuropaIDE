# Mods officiels, presents dans toutes les editions (editions/).
#
# Chaque Mod est construit dans <build>/mods/<id>/ : mod.json, ressources et
# bin/<executable>. Le shell cherche les Mods dans mods/ a cote de son
# executable ou dans le dossier parent (<build>/shell/../mods).

# europa_add_mod(<executable>
#   ID      <identifiant du Mod>
#   SOURCES <fichiers .cpp du main>
#   LIBS    <bibliotheques>)
function(europa_add_mod exe)
  cmake_parse_arguments(ARG "" "ID" "SOURCES;LIBS" ${ARGN})
  set(out ${CMAKE_BINARY_DIR}/mods/${ARG_ID})
  add_executable(${exe} ${ARG_SOURCES})
  target_link_libraries(${exe} PRIVATE europa::modsdk ${ARG_LIBS})
  target_compile_features(${exe} PRIVATE cxx_std_23)
  europa_apply_warnings(${exe})
  # $<0:> : pas de sous-dossier par configuration (Visual Studio, Xcode).
  set_target_properties(${exe} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${out}/bin$<0:>")
  add_custom_command(TARGET ${exe} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/mod.json ${out}/mod.json
    VERBATIM)
  # Un mod.json modifie refait l'edition de liens, donc la copie (Ninja, Make).
  set_property(TARGET ${exe} APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/mod.json)
  if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/resources)
    add_custom_command(TARGET ${exe} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/resources ${out}/resources
      VERBATIM)
  endif()
  # Le shell est construit apres les Mods : ils sont la au premier lancement.
  if(TARGET europa_mods_all)
    add_dependencies(europa_mods_all ${exe})
  endif()
endfunction()

add_custom_target(europa_mods_all)

add_subdirectory(git)
add_subdirectory(docker)
add_subdirectory(web)
add_subdirectory(intelligence)
add_subdirectory(java)
