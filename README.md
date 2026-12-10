# EuropaIDE

IDE natif, multiplateforme (Windows, Linux, macOS) et modulaire : un Core minimal
en C++23, des Mods qui apportent les langages et les outils, et une interface
native écrite en Rust avec NativeUI.

Licence : [MIT](LICENSE). Projet gratuit et open source.

## État

Phase 1 (fondations) en cours. Ce dépôt contient pour l'instant :

| Élément | Rôle | État |
| --- | --- | --- |
| `core/base` | `Error`, `Expected<T>`, `Json`, `Version` (semver), journal | testé |
| `core/async` | pool de threads, `Strand`, `Task<T>` (coroutines), exécuteur UI | testé |
| `core/events` | Event System : bus typé + événements JSON nommés | testé |
| `core/capi` | API C du Core, appelée par le shell Rust | minimale |
| `shell/` | crate Rust `europa-shell` (point d'entrée), liée au Core | squelette, sans fenêtre |

Le document d'architecture du Core décrit la suite (Command System, Settings,
Workspace, Mod Manager, intégration de NativeUI).

## Construire

Prérequis :

- CMake 3.28+ et Ninja
- Un compilateur C++23 : GCC 13+, Clang 19+ (avec libstdc++) ou Apple Clang
  (Xcode 16+), MSVC 17.10+
- [vcpkg](https://vcpkg.io), avec la variable `VCPKG_ROOT`
- Rust stable (pour le shell ; `-DEUROPA_BUILD_SHELL=OFF` s'en passe)

```sh
cmake --preset linux-gcc          # ou linux-clang, macos-clang, windows-msvc
cmake --build --preset linux-gcc
ctest --preset linux-gcc
./build/linux-gcc/shell/europa-shell --selftest
```

Le preset `linux-gcc-asan` active AddressSanitizer et UndefinedBehaviorSanitizer.

## Organisation

```text
cmake/          fonctions CMake du projet (europa_add_library, avertissements, sanitizers)
core/           bibliothèques C++ du Core, une par dossier (include/, src/, tests/)
shell/          interface en Rust (NativeUI), construite par Corrosion
docs/adr/       décisions d'architecture
```

Chaque bibliothèque se déclare en une ligne :

```cmake
europa_add_library(events
  SOURCES src/event_bus.cpp
  DEPS    europa::base europa::async
  TESTS   tests/event_bus_tests.cpp)
```
