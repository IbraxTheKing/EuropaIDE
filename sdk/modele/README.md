# Modèle de Mod

Un Mod complet, construit et testé avec EuropaIDE, à copier pour en
commencer un nouveau. Il montre en une centaine de lignes ce qu'un Mod fait
avec le SDK (`europa::modsdk`, `sdk/include/europa/modsdk/mod.hpp`) :

| Fichier | Rôle |
|---|---|
| `mod.json` | Manifeste : identité, compatibilité (`engines`), activation, commandes, menus, vue, paramètres, service |
| `src/main.cpp` | Le Mod : commande `modele.bonjour`, actions de la vue, service `modele.compteur`, abonnement à `core.document.opened` |
| `resources/views/modele.nuiv` | La vue (widgets natifs NativeUI ; les boutons envoient `view/action`) |
| `resources/views/modele.nuis` | Son style (propriétés natives seulement) |
| `tests/modele_tests.cpp` | Test d'intégration : le Core démarre le Mod et l'utilise |

## Commencer un Mod

1. Copier ce dossier dans `mods/<nom>/`.
2. Dans `mod.json` : changer `id`, `name`, les identifiants des commandes,
   de la vue et du service (tous dans le même espace de noms : l'identifiant
   du Mod ou le premier segment de ses commandes) et le nom de l'exécutable.
3. Dans `CMakeLists.txt` : changer la cible, l'`ID` et le préfixe des tests.
4. Ajouter `add_subdirectory(<nom>)` à `mods/CMakeLists.txt` et
   l'identifiant à une édition (`editions/*.edition.json`).

## Mettre au point

- Page Mods de l'interface : état, processus, services, permissions,
  messages échangés, et bouton « Tracer le protocole » (messages dans le
  panneau Sortie).
- `EUROPA_MODS_TRACE=com.europaide.modele` (ou `*`) trace dès le démarrage.
- `EUROPA_MODS_DIR=<dossier>` : Mods cherchés dans ce dossier.
- Ce que le Mod écrit sur stderr (`mod.log(...)`) apparaît dans la Sortie ;
  stdout est réservé au protocole.

Le protocole complet est dans `docs/mods/protocole.md`.
