# Active les sanitizers listes dans EUROPA_SANITIZERS (GCC et Clang uniquement).
if(EUROPA_SANITIZERS AND NOT MSVC)
  list(JOIN EUROPA_SANITIZERS "," _europa_san)
  add_compile_options(-fsanitize=${_europa_san} -fno-omit-frame-pointer)
  add_link_options(-fsanitize=${_europa_san})
  message(STATUS "EuropaIDE : sanitizers actifs (${_europa_san})")
endif()
