# SDK des Mods hors processus (C++) : protocole JSON-RPC vers l'hote.
europa_add_library(modsdk
  SOURCES src/mod.cpp
  DEPS    europa::base europa::rpc europa::process)
