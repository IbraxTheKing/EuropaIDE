# ADR 0002 : choix de base du projet

- Date : 2026-12-10
- Statut : accepté

| Sujet | Décision |
| --- | --- |
| Standard C++ | C++23 (`std::expected`), en-têtes classiques, pas de modules en phase 1 |
| Compilateurs minimum | GCC 13, Clang 19 (libstdc++) ou Apple Clang de Xcode 16, MSVC 17.10 |
| Dépendances C++ | vcpkg en mode manifeste (`vcpkg.json`, baseline figée) |
| Tests | Catch2 v3, découverts par CTest |
| Licence | MIT |
| Manifeste des Mods | un seul fichier `mod.json` ; éditions en JSON |
| Mods | v1 : Mods officiels signés uniquement ; hors processus par défaut, certains Mods officiels dans le processus du Core pour la latence |

Clang 18 avec libstdc++ 13 n'expose pas `std::expected` (macro
`__cpp_concepts` trop ancienne) : d'où Clang 19 minimum avec libstdc++.
