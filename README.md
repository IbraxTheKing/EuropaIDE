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
| `core/text` | tampon de texte des éditeurs : lignes UTF-8, annuler/rétablir, état enregistré | testé |
| `core/process` | processus enfants avec tubes (fork/exec, CreateProcessW + Job Windows) | testé |
| `core/rpc` | JSON-RPC 2.0 avec le cadrage de LSP : requêtes dans les deux sens, processus enfant, stdio | testé |
| `core/mods` | hôte des Mods : `mod.json`, activation, un processus par Mod, relance, vues et commandes, client LSP | testé |
| `core/capi` | API C du Core, appelée par le shell Rust (version, tampon de texte, hôte des Mods) | testé |
| `sdk/` | SDK C++ des Mods hors processus (`europa::modsdk`) | testé |
| `mods/git` | Mod Git : modifications, index, commit, branches, pull/push | testé |
| `mods/docker` | Mod Docker/Podman : conteneurs, images, volumes, Compose, Dockerfile | testé |
| `mods/web` | Mod HTML/CSS/JSON : serveurs de langage de VS Code (Node.js installé à la demande), grammaires | testé |
| `mods/typescript` | Mod JavaScript et TypeScript : TypeScript 7 natif (serveur LSP), exécution Node.js, débogage js-debug, scripts npm, grammaires | testé (débogage : non testé) |
| `mods/node` | Node.js partagé par les Mods web (recherche, téléchargement, npm) | testé |
| `mods/intelligence` | Mod Intelligence : petit modèle local téléchargeable (llama.cpp), complétion en ligne, commentaires, conversation ; ou point d'accès compatible OpenAI | testé |
| `shell/` | crate Rust `europa-shell` : fenêtre de l'IDE (NativeUI), liée au Core ; coloration, diagnostics, complétion, formatage | première interface |
| `external/nativeui` | NativeUI, sous-module git (widgets natifs GTK 4 / WinUI 3 / AppKit) | — |

![EuropaIDE sous GNOME](docs/screenshots/workbench-gnome.png)

L'interface suit les conventions de chaque OS : explorateur et vues dans une
barre latérale, éditeurs en onglets (`AdwTabBar`, `TabView` WinUI, barre
d'onglets AppKit), panneau du bas (Problèmes, Sortie, Terminal), barre d'état,
menus (menu principal GNOME, `MenuBar` WinUI, barre de menus macOS) et
raccourcis (Ctrl, ⌘ sous macOS).

L'éditeur de code est dessiné par EuropaIDE sur le `Canvas` de NativeUI
(Pango sous GNOME, DirectWrite sous Windows, Core Text sous macOS), au-dessus
du tampon de texte du Core : numéros de ligne, ligne courante, sélection à la
souris (double et triple clic, gouttière) et au clavier, déplacements par mot,
début de ligne « intelligent », indentation automatique, Tab/Maj+Tab sur
plusieurs lignes, couper/copier/coller (ligne entière sans sélection),
annuler/rétablir par mots, guides d'indentation, thème sombre/clair et accent
du système. La coloration syntaxique viendra des Mods de langage, comme
construire, exécuter et déboguer.

Raccourcis de l'éditeur (⌘ au lieu de Ctrl sous macOS) :

| Raccourci | Action |
| --- | --- |
| Ctrl+F / Ctrl+H | Rechercher / remplacer dans le fichier (Alt+C casse, Alt+W mot entier, Alt+R expression régulière, Entrée suivant, Maj+Entrée précédent, Ctrl+Entrée tout remplacer) |
| F3 / Maj+F3 | Occurrence suivante / précédente |
| Ctrl+D / Ctrl+Maj+L | Ajouter l'occurrence suivante / toutes les occurrences comme curseurs |
| Alt+clic, Ctrl+Alt+↑/↓ | Ajouter un curseur ; Échap revient à un seul curseur |
| Alt+↑/↓, Maj+Alt+↑/↓ | Déplacer / dupliquer les lignes |
| Ctrl+Maj+K | Supprimer les lignes |
| Ctrl+G | Aller à la ligne (`ligne:colonne`) |
| Ctrl+- / Ctrl+= | Plier / déplier le bloc (aussi par clic dans la gouttière) |
| Ctrl+Alt+- / Ctrl+Alt+= | Tout plier / tout déplier |
| Ctrl+, | Paramètres (thème, Mods et leurs réglages, `settings.json`) |
| Ctrl+Maj+P | Palette de commandes |

Les fichiers ouverts, l'onglet actif et la position du curseur sont rouverts
avec le dossier (paramètre `editor.restoreSession`).

### Mods

Les Mods officiels sont des exécutables lancés par le Core, un processus par
Mod, qui dialoguent avec lui en JSON-RPC ([protocole](docs/mods/protocole.md)).
Ils sont construits avec l'IDE dans `build/<preset>/mods/` et présents dans
toutes les éditions ([`editions/core.edition.json`](editions/core.edition.json)) :
Git, Docker/Podman, HTML/CSS/JSON et Intelligence. La
page **Mods** de la barre latérale montre leur état et permet de les activer
ou désactiver ; leurs commandes sont dans le menu **Outils**.

Paramètres : `settings.json` dans `%APPDATA%\EuropaIDE` (Windows),
`~/Library/Application Support/EuropaIDE` (macOS) ou `~/.config/europaide`
(Linux), puis `.europaide/settings.json` dans le dossier ouvert :

```jsonc
{
  "com.europaide.git": { "path": "C:/Program Files/Git/cmd/git.exe" },
  "mods.disabled": ["com.europaide.docker"]
}
```

L'assistant (Mod Intelligence) ne fait aucune requête tant qu'aucun modèle
n'est installé. Sa vue (barre latérale, **Assistant**) propose de télécharger
un petit modèle de code, Qwen2.5-Coder 0.5B (676 Mo) ou 1.5B (1,1 Go), et le
serveur officiel de llama.cpp : tout tourne ensuite sur la machine, hors ligne.
Avec un modèle :

- l'éditeur propose la suite du code en gris après une courte pause de frappe :
  **Tab** accepte, **Ctrl+→** accepte un mot, **Échap** ignore ;
- le clic droit dans l'éditeur ajoute **IA : commenter la fonction**,
  **IA : commenter tout le fichier** (le modèle rédige, seul le commentaire est
  inséré, Ctrl+Z l'annule), **IA : expliquer…** et **IA : discuter…** (l'extrait
  est joint à la conversation).

Il peut aussi parler à un autre point d'accès compatible OpenAI : un modèle
GGUF de votre choix, Ollama, LM Studio ou un service distant (clé lue dans une
variable d'environnement, jamais dans le fichier) :

```jsonc
{
  "com.europaide.intelligence": {
    // Autre modèle local, servi par llama.cpp :
    "server": { "model": "C:/modeles/qwen2.5-coder-7b-instruct-q4_k_m.gguf", "args": ["-ngl", "99"] }
    // ou un serveur existant :
    // "endpoint": "http://127.0.0.1:11434/v1", "model": "qwen2.5-coder:7b"
    // "endpoint": "https://api.exemple.com/v1", "model": "…", "apiKeyEnv": "MON_API_KEY"
    // "inlineCompletion": false, "commentLanguage": "English", "enabled": false
  }
}
```

Le document d'architecture du Core décrit la suite (Command System, Settings,
Workspace, Mod Manager, intégration de NativeUI).

## Construire

Le dépôt utilise un sous-module (NativeUI) :

```sh
git clone --recursive https://github.com/IbraxTheKing/EuropaIDE.git
# ou, dans un clone existant :
git submodule update --init
```

Prérequis :

- CMake 3.28+ et Ninja
- Un compilateur C++23 : GCC 13+, Clang 19+ (avec libstdc++) ou Apple Clang
  (Xcode 16+), MSVC 17.10+
- [vcpkg](https://vcpkg.io), avec la variable `VCPKG_ROOT`
- Rust stable (pour le shell ; `-DEUROPA_BUILD_SHELL=OFF` s'en passe)
- Linux : GTK 4.14+ et libadwaita 1.5+ (`libgtk-4-dev libadwaita-1-dev`)
- Windows : le [Windows App Runtime 2.7](https://aka.ms/windowsappsdk/2.7/latest/windowsappruntimeinstall-x64.exe)
  pour lancer l'interface (Windows propose de l'installer au premier lancement)

Sous Windows, le plus simple est Visual Studio 2022 (charge de travail
« Développement Desktop en C++ » avec « Outils CMake C++ pour Windows » et
« Gestionnaire de package vcpkg ») : **Fichier > Ouvrir > Dossier**, choisir
la configuration « Windows, MSVC », **Générer > Générer tout**, puis lancer
`europa-shell.exe`.

```sh
cmake --preset linux-gcc          # ou linux-clang, macos-clang, windows-msvc
cmake --build --preset linux-gcc
ctest --preset linux-gcc
./build/linux-gcc/shell/europa-shell --selftest
./build/linux-gcc/shell/europa-shell .            # ouvre le dossier courant
```

`europa-shell [dossier [fichier…]]` ouvre un dossier et, s'il y en a, des
fichiers. Sous Windows : `build\windows-msvc\shell\europa-shell.exe .`

En CI, le shell n'est construit que si le secret `NATIVEUI_TOKEN` (jeton en
lecture seule sur le dépôt NativeUI, qui est privé) est défini ; sinon seul le
Core l'est.

Le preset `linux-gcc-asan` active AddressSanitizer et UndefinedBehaviorSanitizer.

## Éditions et paquets

Une édition est le Core et une liste de Mods ([`editions/`](editions)) :

| Édition | Fichier | Mods |
| --- | --- | --- |
| **EuropaIDE Core** | `core.edition.json` | Git, Docker/Podman, HTML/CSS/JSON, Intelligence |
| **EuropaIDE Café** | `cafe.edition.json` | ceux de Core (`extends`), plus Java et Kotlin |
| **EuropaIDE Spider** | `spider.edition.json` | ceux de Core (`extends`), plus JavaScript et TypeScript (toute la pile web) |

`-DEUROPA_EDITION=core` (ou `cafe`, `spider`) ne construit et n'installe que les Mods
de l'édition ; sans cette option (développement), tous les Mods le sont. Les
presets `*-release` construisent en Release et empaquettent avec CPack :

```sh
cmake --preset linux-release -DEUROPA_EDITION=cafe   # ou macos-release, windows-release
cmake --build --preset linux-release
cpack --preset linux-release
```

| Système | Paquets |
| --- | --- |
| Windows x64 | `EuropaIDE-<Édition>-<version>-windows-x64.zip` et installateur `.exe` (menu Démarrer, désinstallation) |
| Linux x64 | `.tar.gz` (lanceur `bin/europaide-<édition>`) et `.deb` (`europaide-core`, `europaide-cafe`, `europaide-spider`) |
| macOS arm64 | `.dmg` contenant `EuropaIDE <Édition>.app` (non signée : clic droit > Ouvrir la première fois) |

Le workflow **Éditions** (`.github/workflows/editions.yml`) produit les paquets
de chaque édition pour les trois systèmes sur chaque push sur `main`, à la
demande (Actions > Éditions > Run workflow) et sur les pull requests qui
touchent la construction. Ils sont dans les artefacts du run pendant 14 jours ;
rien n'est publié. Les éditions s'installent côte à côte. Sous Windows,
l'interface demande le Windows App Runtime 2.7 au premier lancement s'il manque.

## Organisation

```text
cmake/          fonctions CMake du projet (europa_add_library, éditions, installation, paquets)
editions/       éditions (Core, Café, Spider) : listes de Mods
packaging/      fichiers des paquets (Info.plist macOS, .desktop Linux)
core/           bibliothèques C++ du Core, une par dossier (include/, src/, tests/)
shell/          interface en Rust (NativeUI), construite par Corrosion
external/       sous-modules (NativeUI)
docs/adr/       décisions d'architecture
```

Chaque bibliothèque se déclare en une ligne :

```cmake
europa_add_library(events
  SOURCES src/event_bus.cpp
  DEPS    europa::base europa::async
  TESTS   tests/event_bus_tests.cpp)
```
