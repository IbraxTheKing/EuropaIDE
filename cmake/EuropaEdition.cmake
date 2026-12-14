# Edition a construire : EUROPA_EDITION=core|cafe|spider|<chemin vers un .edition.json>.
#
# Une edition (editions/<nom>.edition.json) liste ses Mods et peut en etendre
# une autre (« extends » : identifiant de l'edition parente). Vide (defaut,
# developpement) : tous les Mods du depot sont construits et installes.
#
# Variables definies :
#   EUROPA_EDITION_ID, EUROPA_EDITION_NAME, EUROPA_EDITION_SLUG (core, cafe, spider...)
#   EUROPA_EDITION_MODS : identifiants des Mods de l'edition (parents compris),
#                         vide si toutes les editions sont confondues.
# et le fichier <build>/mods/edition.json, lu par le shell (titre de la fenetre)
# et installe avec les Mods.

set(EUROPA_EDITION "" CACHE STRING
  "Edition a construire et empaqueter : core, cafe, spider, ou chemin d'un .edition.json (vide : tous les Mods)")

set(_europa_editions_dir ${PROJECT_SOURCE_DIR}/editions)

# Lit l'identifiant d'un fichier d'edition.
function(_europa_edition_id file out)
  file(READ ${file} _json)
  string(JSON _id ERROR_VARIABLE _err GET "${_json}" edition id)
  if(_err)
    message(FATAL_ERROR "${file} : edition.id manquant (${_err})")
  endif()
  set(${out} ${_id} PARENT_SCOPE)
endfunction()

# Collecte les Mods d'une edition et de ses parentes (parentes d'abord).
function(_europa_edition_collect file out_mods depth)
  if(depth GREATER 8)
    message(FATAL_ERROR "Editions : chaine « extends » trop longue ou cyclique (${file})")
  endif()
  file(READ ${file} _json)
  set(_mods "")
  string(JSON _parent ERROR_VARIABLE _err GET "${_json}" edition extends)
  if(NOT _err AND _parent)
    set(_parent_file "")
    file(GLOB _candidates ${_europa_editions_dir}/*.edition.json)
    foreach(_c IN LISTS _candidates)
      _europa_edition_id(${_c} _cid)
      if(_cid STREQUAL _parent)
        set(_parent_file ${_c})
      endif()
    endforeach()
    if(NOT _parent_file)
      message(FATAL_ERROR "${file} etend « ${_parent} », introuvable dans ${_europa_editions_dir}")
    endif()
    math(EXPR _next "${depth} + 1")
    _europa_edition_collect(${_parent_file} _mods ${_next})
  endif()
  string(JSON _n ERROR_VARIABLE _err LENGTH "${_json}" mods)
  if(NOT _err AND _n GREATER 0)
    math(EXPR _last "${_n} - 1")
    foreach(_i RANGE ${_last})
      string(JSON _id GET "${_json}" mods ${_i} id)
      list(APPEND _mods ${_id})
    endforeach()
  endif()
  list(REMOVE_DUPLICATES _mods)
  set(${out_mods} ${_mods} PARENT_SCOPE)
endfunction()

set(EUROPA_EDITION_ID "")
set(EUROPA_EDITION_NAME "EuropaIDE")
set(EUROPA_EDITION_SLUG "dev")
set(EUROPA_EDITION_MODS "")

if(EUROPA_EDITION)
  if(EUROPA_EDITION MATCHES "\\.json$")
    get_filename_component(_file ${EUROPA_EDITION} ABSOLUTE BASE_DIR ${PROJECT_SOURCE_DIR})
  else()
    set(_file ${_europa_editions_dir}/${EUROPA_EDITION}.edition.json)
  endif()
  if(NOT EXISTS ${_file})
    file(GLOB _known RELATIVE ${_europa_editions_dir} ${_europa_editions_dir}/*.edition.json)
    list(TRANSFORM _known REPLACE "\\.edition\\.json$" "")
    message(FATAL_ERROR "Edition « ${EUROPA_EDITION} » inconnue. Editions disponibles : ${_known}")
  endif()
  get_filename_component(_name ${_file} NAME)
  string(REGEX REPLACE "\\.edition\\.json$" "" EUROPA_EDITION_SLUG ${_name})
  file(READ ${_file} _json)
  string(JSON EUROPA_EDITION_ID GET "${_json}" edition id)
  string(JSON EUROPA_EDITION_NAME GET "${_json}" edition name)
  _europa_edition_collect(${_file} EUROPA_EDITION_MODS 0)
  list(JOIN EUROPA_EDITION_MODS ", " _list)
  message(STATUS "Edition : ${EUROPA_EDITION_NAME} (${EUROPA_EDITION_ID}) — Mods : ${_list}")
endif()

# Fichier lu par le shell : nom affiche et Mods attendus.
set(_mods_json "[]")
set(_i 0)
foreach(_m IN LISTS EUROPA_EDITION_MODS)
  string(JSON _mods_json SET "${_mods_json}" ${_i} "\"${_m}\"")
  math(EXPR _i "${_i} + 1")
endforeach()
set(_edition_json "{}")
string(JSON _edition_json SET "${_edition_json}" id "\"${EUROPA_EDITION_ID}\"")
string(JSON _edition_json SET "${_edition_json}" name "\"${EUROPA_EDITION_NAME}\"")
string(JSON _edition_json SET "${_edition_json}" version "\"${EUROPA_VERSION_FULL}\"")
string(JSON _edition_json SET "${_edition_json}" mods "${_mods_json}")
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/mods/edition.json CONTENT "${_edition_json}\n" @ONLY)

# Vrai si le Mod <id> fait partie de l'edition (toujours vrai sans edition).
function(europa_mod_in_edition id out)
  if(NOT EUROPA_EDITION OR id IN_LIST EUROPA_EDITION_MODS)
    set(${out} TRUE PARENT_SCOPE)
  else()
    set(${out} FALSE PARENT_SCOPE)
  endif()
endfunction()

# Apres add_subdirectory(mods) : chaque Mod de l'edition doit exister.
function(europa_check_edition_mods)
  get_property(_built GLOBAL PROPERTY EUROPA_MODS_BUILT)
  foreach(_m IN LISTS EUROPA_EDITION_MODS)
    if(NOT _m IN_LIST _built)
      message(FATAL_ERROR "Edition ${EUROPA_EDITION_NAME} : le Mod ${_m} n'existe pas dans mods/")
    endif()
  endforeach()
endfunction()
