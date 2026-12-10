# ADR 0001 : interface en Rust, Core en C++

- Date : 2026-12-10
- Statut : accepté

## Contexte

La spécification prévoit un Core en C++ et une interface native via NativeUI.
NativeUI existe déjà : c'est une bibliothèque Rust (GTK 4 + libadwaita testé,
AppKit en validation, WinUI 3 à venir), sans API C ni C++.

## Décision

L'interface d'EuropaIDE est écrite en Rust (crate `europa-shell`), directement
avec NativeUI. Elle appelle le Core C++ par une API C (`core/capi`,
`europa_core.h`).

- Le shell possède `main` et la boucle d'événements de NativeUI.
- L'API C a deux familles d'appels : requêtes et notifications JSON (même forme
  que l'ABI des Mods) et appels directs pour le texte de l'éditeur.
- Le shell ne contient aucune logique métier : toute action passe par une
  commande du Core.
- CMake reste le point d'entrée ; Corrosion construit la partie Rust.

## Conséquences

- La CI installe une chaîne Rust stable en plus des compilateurs C++.
- Les éléments manquants de NativeUI pour un IDE (surface de dessin pour
  l'éditeur, panneaux ancrables, onglets, menus, back-end WinUI 3) s'écrivent
  en Rust, dans NativeUI.
- Corrosion ne suit pas les dépendances transitives des bibliothèques
  statiques : `shell/CMakeLists.txt` les liste explicitement.
- Sous Windows, Rust se lie toujours a la CRT release (`/MD`). Un build Debug
  C++ utilise la CRT de debug (`/MDd`) et l'edition de liens du shell echoue.
  Le preset `windows-msvc` construit donc en `RelWithDebInfo`.

## Écart provisoire (2026-12-10)

La première interface lit et écrit les fichiers elle-même
(`shell/src/workspace.rs` : arborescence, recherche, branche Git, ouverture et
enregistrement), parce que le Workspace du Core n'existe pas encore. Ce module
est isolé : les vues n'appellent que ses fonctions publiques, qui deviendront
des appels à l'API C du Core quand `core/workspace` sera écrit.

NativeUI est inclus comme sous-module git (`external/nativeui`), épinglé sur un
commit précis.
