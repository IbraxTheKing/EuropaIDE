# Copie Microsoft.WindowsAppRuntime.Bootstrap.dll a cote de europa-shell.exe.
# NativeUI (build.rs du backend WinUI) la depose dans le dossier de sortie de
# cargo, mais Corrosion copie l'executable ailleurs : sans la DLL, l'interface
# ne peut pas demarrer le Windows App Runtime.
# Usage : cmake -DSEARCH_DIR=<dossier cargo> -DDEST_DIR=<dossier de l'exe> -P ce_fichier
set(_dll Microsoft.WindowsAppRuntime.Bootstrap.dll)
file(GLOB_RECURSE _found LIST_DIRECTORIES false "${SEARCH_DIR}/*/${_dll}")
list(FILTER _found INCLUDE REGEX "/(release|debug)/${_dll}$")
if(NOT _found)
  file(GLOB_RECURSE _found LIST_DIRECTORIES false "${SEARCH_DIR}/*/${_dll}")
endif()
if(NOT _found)
  message(WARNING "${_dll} introuvable sous ${SEARCH_DIR} : copiez-la a cote de europa-shell.exe")
  return()
endif()
list(GET _found 0 _src)
file(COPY_FILE "${_src}" "${DEST_DIR}/${_dll}" ONLY_IF_DIFFERENT)
