# Protocole des Mods hors processus (Mod API 1.8)

Un Mod hors processus est un exécutable lancé par l'hôte des Mods du Core
(`core/mods`). Il dialogue avec l'hôte en **JSON-RPC 2.0** sur son entrée et sa
sortie standard, avec le cadrage de LSP :

```text
Content-Length: 52\r\n
\r\n
{"jsonrpc":"2.0","id":1,"method":"initialize",...}
```

`stdout` est réservé au protocole. Tout ce que le Mod écrit sur `stderr`
apparaît, ligne par ligne, dans la sortie de l'IDE (`[git] …`).

Les Mods C++ utilisent le SDK (`sdk/`, `europa::modsdk`), qui gère tout ce qui
suit ; un Mod peut aussi être écrit dans un autre langage.

## Manifeste

Le manifeste `mod.json` (schéma : [`schemas/mod.schema.json`](schemas/mod.schema.json))
déclare l'exécutable et ce que le Mod apporte :

```json
{
  "manifestVersion": 1,
  "id": "com.europaide.git",
  "activation": ["workspaceContains:.git", "onView:git.changes"],
  "entryPoints": { "process": { "executable": "bin/europa-mod-git${exe}" } },
  "contributes": {
    "views": [{ "id": "git.changes", "title": "Contrôle de code source", "location": "sidebar", "container": "scm" }],
    "viewContainers": [{ "id": "docker", "title": "Conteneurs", "icon": "container" }],
    "commands": [{ "id": "git.pull", "title": "Tirer (pull)", "category": "Git" }]
  }
}
```

- `${exe}` vaut `.exe` sous Windows, rien ailleurs ; `${platform}` vaut
  `linux-x64`, `windows-arm64`… ; `${modDir}` est le dossier du Mod.
- Activation : `onStartup`, `workspaceContains:<motif>` (`**/Dockerfile`,
  `.git`…), `onLanguage:<id>` (`onLanguage:*` : premier document ouvert,
  quel que soit son langage), `onCommand:<id>`, `onView:<id>`. Sans
  évènement correspondant, le Mod démarre à sa première commande ou quand sa
  vue s'affiche. À l'ouverture d'un espace de travail, l'hôte parcourt **une
  seule fois** tous ses dossiers (12 niveaux, 100 000 entrées au plus ;
  `.git`, `node_modules`, `build`, `target`… non parcourus) et active les
  Mods dont un motif `workspaceContains` correspond ; aucun Mod officiel
  n'utilise `onStartup`, si bien qu'un dossier vide ne démarre aucun Mod. La
  liste `mods` donne la raison de chaque activation (`activatedBy` : chemin
  trouvé, langage, `demande`…).
- `views[].container` : `scm` (page Contrôle de code source) ou un conteneur
  de `viewContainers`, qui ajoute un bouton à la barre latérale.
- `commands[].menu: false` : la commande attend des arguments et n'apparaît
  pas dans le menu **Outils**.
- `runtime.restartPolicy` : `on-failure` (défaut) relance un Mod qui s'arrête
  anormalement, trois fois au plus.
- `runtime.maxMemoryMb` : mémoire résidente maximale du processus du Mod
  (entier ≥ 16) ; voir « Mod API 1.8 : sécurité ».

Les Mods sont cherchés dans `EUROPA_MODS_DIR` puis dans `mods/` à côté de
l'exécutable de l'IDE ou dans son dossier parent (`build/<preset>/mods`).

## Cycle de vie

| Sens | Message | Rôle |
| --- | --- | --- |
| hôte → Mod | requête `initialize` | `{modApi, core: {version}, mod: {id, dir}, workspace: {root, folders}, platform, settings}` (`folders` : tous les dossiers de l'espace de travail, `root` en premier) |
| hôte → Mod | notification `initialized` | le Mod peut publier ses vues |
| hôte → Mod | requête `shutdown` | arrêt demandé : terminer le travail en cours |
| hôte → Mod | notification `exit` | le Mod se termine (sinon il est tué après 1,5 s) |

`settings` contient la clé du Mod dans les paramètres de l'utilisateur
(`settings.json` dans le dossier de configuration, puis
`.europaide/settings.json` dans l'espace de travail).

Variables d'environnement du Mod : `EUROPA_MOD_ID`, `EUROPA_MOD_DIR`,
`EUROPA_WORKSPACE`. Son dossier de travail est l'espace de travail.

## De l'hôte vers le Mod

| Message | Paramètres |
| --- | --- |
| requête `command/execute` | `{command, args: []}` → résultat de la commande |
| notification `view/opened` | `{view}` : la vue vient d'être affichée |
| notification `view/action` | `{view, item, action, value}` : `item` vide = la vue elle-même ; `action` = `open` quand un élément est activé ; `value` = texte du champ de saisie |
| notification `workspace/didOpen` | `{path, language}` ; aussi envoyée juste après `initialized` pour chaque document déjà ouvert |
| notification `workspace/didSave` | `{path}` |
| notification `window/focus` | — |
| notification `workspace/didChangeFolders` | `{root, folders}` : dossiers ajoutés ou retirés de l'espace de travail |

## Du Mod vers l'hôte

| Notification | Paramètres |
| --- | --- |
| `view/update` | contenu d'une vue (ci-dessous) |
| `status/set` | élément de barre d'état `{id, text, tooltip, icon, command}` ; `text` vide le retire ; `git.branch` remplace l'affichage intégré de la branche |
| `output/append` | `{text}` : ajouté à la sortie de l'IDE |
| `window/showMessage` | `{level: info\|warning\|error, text}` |
| `editor/open` | `{path, line}` |
| `progress/report` | `{id, title, done}` : tâche longue affichée dans la barre d'état |

Requête `host/info` : renvoie `{modApi, core, workspace}`.

Requête `languageServers/request` : `{server, method, params}` → résultat de
la requête envoyée à un serveur de langage déclaré par ce Mod (par exemple
`workspace/executeCommand` vers JDT LS). Le serveur est démarré si besoin.

Les notifications propres à un serveur (`language/status` de JDT LS…, hors
`$/…`, `textDocument/…`, `window/…`) sont transmises au Mod qui l'a déclaré :
notification `languageServers/notification` `{server, method, params}`.

## Mod API 1.1 : contrat du Core

La version 1.1 ajoute, sans rien casser de la 1.0, les services génériques
que le Core rend à tous les Mods. `initialize` reçoit en plus
`host: {modApi, capabilities}` (`commands`, `context`, `events`, `settings`,
`permissions`, `languageServers`, `debug`) et `permissions` (identifiants
déclarés) ; `settings` contient désormais les valeurs **effectives**.

### Compatibilité et dépendances

Au démarrage, l'hôte vérifie chaque manifeste ; un Mod qu'il ne peut pas
servir passe à l'état `incompatible` (raison dans `error`), n'est jamais
lancé, et ses commandes ne sont pas enregistrées :

- `engines.modApi` doit accepter la version de l'hôte (`^1.0` accepte 1.1) ;
- `engines.core` doit accepter la version du Core (les Mods officiels,
  livrés avec lui, déclarent `*`) ;
- `platforms`, s'il est présent, doit contenir la plateforme courante ou `any` ;
- chaque dépendance `required` de `dependencies.mods` doit être installée,
  dans la plage demandée et compatible ; chaque capacité requise de
  `dependencies.capabilities` doit être fournie (`provides`) par un Mod
  compatible. L'incompatibilité se propage aux Mods qui en dépendent.

Activer un Mod active d'abord ses dépendances requises (`activatedBy` :
`dependance de …`). Si l'une est désactivée, le Mod ne démarre pas.

Plages : `*`, `1.x`, `1.2`, `^1.4`, `~1.4.2`, `>=1.2.0 <2.0.0`, `=1.2.3`,
alternatives `||`. Versions de 1 à 4 nombres (`27.1.0.2`).

### Espaces de noms

Les noms d'un Mod (clés de contexte, évènements, commandes créées à
l'exécution) commencent par l'un de ses espaces de noms : son identifiant
(`com.europaide.git.`) ou le premier segment de ses commandes déclarées
(`git.` pour `git.pull`). Le premier Mod qui revendique un segment le garde.

### Commandes

Le Core tient le registre de toutes les commandes : `contributes.commands`
(`id`, `title`, `description`, `category`, `icon`, `menu`, `enablement`) et
les raccourcis de `contributes.keybindings` (`command`, `key`, `mac`,
`when`), rattachés à leur commande. `enablement` est une clause `when` : la
commande n'est exécutable que si elle est vraie (et si son Mod n'est ni
désactivé ni incompatible).

| Sens | Message | Rôle |
| --- | --- | --- |
| Mod → hôte | requête `commands/execute` `{command, args}` | exécute une commande ; celle d'un autre Mod demande la permission `commands.execute` (portée `commands` : motifs d'ids). Le Mod qui la reçoit voit `caller`. |
| Mod → hôte | requête `commands/register` `{id, title, description, category, enablement}` | commande créée à l'exécution (espace de noms du Mod) |
| Mod → hôte | requête `commands/unregister` `{id}` | retire une commande créée à l'exécution |
| Mod → hôte | requête `commands/list` | registre complet |

Erreurs : `-32010` permission refusée, `-32011` commande inconnue ou
indisponible.

### Contexte et clauses `when`

Le contexte est un ensemble de clés : l'interface pose les siennes
(`{"type": "context", "values": {...}}`), un Mod les siennes par la
notification `context/set` `{key, value}` ou `{values: {...}}` (espace de
noms du Mod ; `null` retire la clé). Syntaxe des clauses : `!`, `&&`, `||`,
parenthèses, `==`, `!=`, `<`, `<=`, `>`, `>=`, `in` (`'kt' in ext.list`),
`=~ /regex/i` ; littéraux `'texte'`, nombres, `true`, `false` ; une clé
absente vaut faux.

### Évènements

| Sens | Message | Rôle |
| --- | --- | --- |
| Mod → hôte | requête `events/subscribe` `{events: [...]}` | noms exacts, `préfixe.*` ou `*` ; renvoie la liste suivie |
| Mod → hôte | requête `events/unsubscribe` `{events: [...]}` | liste vide : tout |
| Mod → hôte | notification `events/publish` `{event, data}` | nom dans un espace de noms du Mod |
| hôte → Mod | notification `events/notify` `{event, source, data}` | `source` : `core` ou l'id du Mod émetteur |

Évènements du Core : `core.document.opened|changed|saved|closed`
(`{path, language}`, plus `version` pour `changed`, jamais le texte),
`core.workspace.foldersChanged`, `core.workspace.scanned`,
`core.mod.stateChanged` (`{id, state, error}`), `core.context.changed`,
`core.settings.changed` (`{mod}`).

### Paramètres

`contributes.settings` donne le schéma JSON des paramètres du Mod (fichier
relatif au Mod, ou objet en ligne). Valeur effective : `default` du schéma,
puis `settings.json` de l'utilisateur, puis `.europaide/settings.json` du
projet, sous la clé du Mod. Une valeur invalide est ignorée (ligne dans la
sortie) et la couche du dessous s'applique. Propriété `scope` : `user`
(jamais par projet : chemins d'outils…), `workspace` ou `any` (défaut).
Validation : `type`, `enum`, `const`, `minimum`, `maximum`,
`exclusiveMinimum`, `exclusiveMaximum`, `minLength`, `maxLength`, `pattern`,
`items`, `properties`, `required`, `minItems`, `maxItems`.

| Sens | Message | Rôle |
| --- | --- | --- |
| Mod → hôte | requête `settings/get` | `{settings, schema}` |
| Mod → hôte | requête `settings/update` `{key, value, target: user\|workspace}` | validé, écrit dans le fichier (`null` retire) ; renvoie `{settings}` |
| hôte → Mod | notification `settings/didChange` `{settings}` | valeurs effectives modifiées |

L'interface donne les fichiers (`settingsFiles: {user, workspace}` dans la
configuration de l'hôte), demande une relecture par `{"type":
"reloadSettings"}` et écrit pour l'utilisateur par `{"type":
"updateSetting", "mod", "key", "value", "target", "requestId"}`. La liste
`mods` expose `settings: {schema, values}` de chaque Mod, pour la page
Préférences. Les commentaires d'un fichier réécrit sont perdus.

### Permissions

Les permissions déclarées (`permissions[]`) sont listées dans `mods` et
données au Mod à l'initialisation. Le Core vérifie celles des opérations
qu'il fait au nom d'un Mod : `commands.execute` (commandes d'autres Mods),
`process.spawn` (serveurs de langage lancés par `languageServers/register`).
Les portées sont appliquées strictement (Mod API 1.8) : `paths` pour
`fs.read`/`fs.write`, `executables` pour `process.spawn`, `services` et
`commands` ; voir « Mod API 1.8 : sécurité ».

## Mod API 1.2 : tâches, processus et outils

Le Core gère les processus externes pour les Mods et l'interface : un Mod
n'a plus à écrire lui-même lancement, lecture des sorties, annulation ou
ordonnancement. `host.capabilities` contient `tasks` et `tools`.

### Tâches

Une tâche : `{name, label, group, command, args, cwd, env, input,
background, capture, dependsOn, dependsOrder, problemMatcher}`.

- `command` : nom cherché dans le `PATH`, chemin absolu, ou chemin relatif
  **au Mod** (outil livré avec lui). Variables : `${workspace}`,
  `${modDir}`, `${exe}`, `${platform}`.
- `cwd` : relatif à l'espace de travail (sa racine par défaut).
- `background` : tâche longue (serveur, surveillance) ; hors de la limite
  de 4 tâches simultanées, les autres attendent leur tour.
- `dependsOn` : tâches nommées lancées avant, en séquence (défaut) ou en
  parallèle (`dependsOrder: "parallel"`). Une dépendance en échec empêche la
  tâche ; une dépendance circulaire est refusée.
- `capture` : sortie complète (1 Mio par flux au plus) dans l'évènement de fin.
- L'annulation arrête aussi les sous-processus (groupe de processus sous
  Linux et macOS, Job Object sous Windows).

Déclarées dans `contributes.tasks` (nom dans un espace de noms du Mod,
permission `process.spawn` requise), elles apparaissent dans le menu
**Outils › Tâches** de l'interface.

### Analyseurs de sortie

`contributes.problemMatchers` (ou `tasks/defineMatcher`) : `{name, regexp,
file, line, column, severity, message, code, source, defaultSeverity,
progress}`. `regexp` est appliquée à chaque ligne (stdout et stderr) ; les
nombres sont les groupes de chaque champ (défauts : 1 à 5). Une ligne
reconnue devient un diagnostic (lignes et colonnes de l'outil comptées à
partir de 1, chemins relatifs au dossier de travail), affiché dans
**Problèmes** sous la source `task:<nom>` ; relancer la tâche efface les
précédents. `progress` : expression dont le groupe 1 est un pourcentage.

### Messages

| Sens | Message | Rôle |
| --- | --- | --- |
| Mod → hôte | requête `tasks/run` `{task: "nom"}` ou une tâche | renvoie `{runId}` ; avec `wait: true`, la réponse arrive à la fin (évènement `ended`). `forwardOutput: true` : la sortie est aussi envoyée au Mod |
| Mod → hôte | requête `tasks/define` | tâche nommée (espace de noms du Mod) |
| Mod → hôte | requête `tasks/defineMatcher` | analyseur nommé (espace de noms du Mod) |
| Mod → hôte | requête `tasks/cancel` `{runId}` | annule une exécution du Mod (et celles de son groupe) |
| Mod → hôte | requête `tasks/list` | `{definitions, runs}` |
| hôte → Mod | notification `tasks/didChange` | évènements des tâches du Mod : `queued`, `started`, `progress`, `diagnostics`, `ended` (`output` si demandé) |
| Mod → hôte | requête `tools/detect` `{name \| names, paths, versionArgs, versionRegex, version, timeoutMs, refresh}` | `{found, path, version, satisfies, output}` ; résultat gardé pour la session |

Lancer une tâche ponctuelle, ou une tâche nommée, demande `process.spawn`
(portée `executables` appliquée). Désactiver un Mod annule ses tâches.
Évènements du bus : `core.task.started`, `core.task.ended`.

Interface : `{"type": "runTask", "task" | tâche, "requestId"}`,
`{"type": "cancelTask", "runId"}` ; elle reçoit `tasks` (`{definitions}`)
et `task` (chaque évènement, sortie comprise).

## Mod API 1.3 : documents et fichiers

Les fichiers passent par le Core, qui vérifie les permissions, prévient
l'interface et les autres Mods. `host.capabilities` contient `documents`
et `files`.

### Accès au disque

Chemins absolus (UTF-8). Lire demande `fs.read`, écrire `fs.write` (qui
permet aussi de lire). La portée `paths` liste des dossiers (tout leur
contenu) ou des motifs ; variables `${workspace}` (chaque dossier de
l'espace de travail), `${modDir}`, `${home}`. Portée absente : tout chemin.
Le dossier du Mod est toujours lisible. Un refus répond l'erreur `-32010`.

| Sens | Message | Rôle |
| --- | --- | --- |
| Mod → hôte | requête `fs/read` `{path, encoding: "utf8" \| "base64"}` | `{text}` ou `{base64}` |
| Mod → hôte | requête `fs/write` `{path, text \| base64, createParents}` | écrit (dossiers parents créés par défaut) |
| Mod → hôte | requête `fs/stat` `{path}` | `{exists, type, size, mtime}` |
| Mod → hôte | requête `fs/list` `{path}` | `[{name, type}]` |
| Mod → hôte | requêtes `fs/mkdir`, `fs/delete` `{path, recursive}`, `fs/rename` `{path, to}` | les deux chemins de `rename` sont vérifiés |
| Mod → hôte | requête `fs/watch` `{id, patterns}` | surveillance ; motifs relatifs aux dossiers de l'espace de travail (`*` traverse les `/`) ; `.git`, `node_modules`, `build`… ignorés |
| Mod → hôte | requête `fs/unwatch` `{id}` | |
| hôte → Mod | notification `fs/didChange` `{id, changes: [{path, type}]}` | `created`, `changed`, `deleted` (relevés périodiques, portables) |

Chaque écriture du Core émet vers l'interface `{"type": "filesChanged",
changes, source}` et publie `core.files.changed`.

### Types de documents

`contributes.documentTypes` : `{id, name, language, extensions, filenames,
patterns, binary, editor, priority}`. Chaque langage déclaré est aussi un
type de document (priorité -1). Le type d'un fichier est le plus précis :
nom exact, puis extension la plus longue, puis motif ; ensuite la
priorité. L'interface reçoit `documentTypes` (`{types, saveParticipants}`)
et peut demander `{"type": "documentType", path, requestId}`.

| Sens | Message | Rôle |
| --- | --- | --- |
| Mod → hôte | requête `documents/typeOf` `{path}` | `{type, candidates}` |
| Mod → hôte | requête `documents/list` | documents ouverts `[{path, language, version}]` |
| Mod → hôte | requête `documents/get` `{path}` | texte courant, non enregistré compris (`open: true`), sinon lu sur le disque (`fs.read`) |
| Mod → hôte | requête `documents/applyEdit` `{edit, label}` | WorkspaceEdit LSP appliqué par l'interface ; `fs.write` vérifié pour chaque fichier |
| Mod → hôte | requête `documents/registerSaveParticipant` `{languages, patterns}` | comme `contributes.saveParticipants` |
| hôte → Mod | requête `documents/willSave` `{path, language, text, reason}` | le Mod renvoie des `TextEdit` à appliquer avant l'enregistrement |

### Avant l'enregistrement

L'interface envoie `{"type": "willSave", path, language, requestId}` ;
l'hôte interroge les participants concernés et répond `{path, edit,
participants}` en 1,5 s au plus (un participant trop lent est ignoré).
L'interface applique `edit` puis enregistre.

### Opérations de l'explorateur

L'interface signale `didCreateFiles` / `didDeleteFiles` (`{files: [path]}`)
et `didRenameFiles` (`{files: [{from, to}]}`) : les Mods reçoivent
`workspace/didCreateFiles`… et le bus `core.files.created|deleted|renamed`
puis `core.files.changed`.

## Mod API 1.4 : interface déclarative

L'interface d'un Mod se décrit dans son manifeste et en balisage NativeUI ;
le Core vérifie tout et l'interface la dessine avec des widgets natifs.
`host.capabilities` contient `ui`.

### Vues en balisage

`contributes.views[]` accepte `markup` (fichier `.nuiv`) et `style`
(fichier `.nuis`), relatifs au dossier du Mod (un chemin qui en sort, ou
un fichier absent, est refusé et journalisé). Le balisage est celui de
NativeUI (`docs/vues-et-styles.md` de NativeUI) : `VBox`, `HBox`, `Label`,
`Button`, `LineEdit`, `Switch`, `CheckBox`, `ComboBox`, `List`,
`ProgressBar`, `TextEdit`… La feuille de style est chargée dans la couche
`mod:<id>` ; ses sélecteurs commencent de préférence par l'id de la vue.

```xml
<VBox id="docker.etat">
  <Label id="resume" text="Aucun conteneur"/>
  <Switch id="auto"/>
  <List id="conteneurs"/>
  <Button action="docker.refresh" icon="refresh">Actualiser</Button>
</VBox>
```

- Actions vers le Mod : notification `view/action` `{view, item: "", action,
  value}`. Un bouton envoie son `action` ; un champ (Entrée), une case, un
  interrupteur, une liste ou une liste déroulante envoie l'id du widget et
  sa valeur (`"true"`, texte, indice de ligne).
- Mod → hôte : notification `view/set` `{view, values: {id: {text,
  visible, enabled, checked, value, items, selected, tooltip}}}`. Seulement
  pour une vue que le Mod déclare. `items` : chaînes ou `{label,
  description, icon, indent}`.

L'interface reçoit `views` (vues vérifiées, `markupPath`, `stylePath`
absolus) et `viewSet`.

### Menus, barre d'outils, palette

`contributes.menus` : `{emplacement: [{command, when, group, order,
title, icon}]}`. Emplacements : `commandPalette`, `editor/context`,
`explorer/context`, `view/title`, `toolbar` (et, réservés, `editor/title`,
`view/item/context`, `tools`). La commande doit exister ou appartenir à
l'espace de noms du Mod (commande enregistrée plus tard). Les entrées sont
triées par groupe, ordre et titre ; l'interface reçoit `menus`.

Une entrée n'est montrée que si sa clause `when` est vraie et sa commande
disponible (`enablement`). Clés de contexte : celles des Mods
(`context/set`) et celles de l'interface : `editorLangId`, `resourcePath`,
`resourceFilename`, `resourceExtname` (point compris),
`explorerResourceIsFolder`, `view`. L'interface transmet au Core
`editorLangId`, `resourceFilename` et `resourceExtname` du document
courant : les clauses `enablement` peuvent s'en servir.

Arguments reçus par la commande : `[chemin]` (éditeur, explorateur),
`[id de la vue]` (titre de vue), `[]` (barre d'outils, palette).

La palette (Ctrl+Maj+P) liste les actions de l'IDE et les commandes
disponibles des Mods ; une commande citée dans `commandPalette` y prend son
titre et sa clause `when`.

### Raccourcis

`contributes.keybindings` : `{command, key, mac, when}` ; `key` s'écrit
`ctrl+shift+g` (ctrl et cmd = touche principale : Ctrl, ou ⌘ sur macOS).
Un raccourci déjà pris par l'IDE ou par un Mod chargé avant est ignoré
(journalisé) ; `when` est vérifiée au moment de la frappe.

### Pour l'interface

L'API C expose `europa_when_evaluate(clause, contexte)` (1, 0, ou -1 si
illisible) : une seule implémentation des clauses, dans le Core.

## Mod API 1.5 : éditeurs spécialisés

Un Mod peut ouvrir certains fichiers dans un éditeur autre que l'éditeur de
texte, sans écrire de code d'interface : l'interface dessine, le Mod donne le
sens. `host.capabilities` contient `editors`.

### Déclaration

`contributes.customEditors[]` : `{id, title, kind, filePatterns, priority,
markup, style}`. `id` est dans l'espace de noms du Mod ; `filePatterns`
(obligatoire) : motifs de noms (`*.uml.json`) ou de chemins
(`*/diagrams/*.json`) ; `priority` : `default` (le fichier s'ouvre dans cet
éditeur) ou `option` (l'éditeur de texte reste le choix par défaut).
`kind` :

- `graph` : éditeur de graphes générique de l'interface (nœuds à en-tête et
  compartiments, liens stylés, outils, glisser, relier, renommer,
  supprimer). Aucun sens n'y est codé : UML, schémas, automates… sont des
  Mods.
- `view` : vue `.nuiv`/`.nuis` du Mod (`markup`, `style`, vérifiés comme les
  vues de la Mod API 1.4), mise à jour par `editor/update` (`values`, comme
  `view/set`) et dont les actions arrivent par `editor/edit`.

L'interface reçoit `customEditors` (éditeurs vérifiés, avec `mod`, `kind`,
`priority`, `markupPath`).

### Sessions

Chaque fichier ouvert est une session (`session`, chaîne opaque).

| Message (hôte → Mod) | Type | Paramètres | Réponse |
|---|---|---|---|
| `editor/open` | requête | `{session, editor, path, text}` (le Core lit le fichier) | état |
| `editor/edit` | requête | `{session, edit}` | état |
| `editor/save` | requête | `{session, path}` | `{text}` : l'interface l'écrit |
| `editor/close` | notification | `{session}` | — |

État : `{document, modified, message, select}`. Le Mod peut aussi pousser
un état par la notification `editor/update` `{session, ...état}` (seulement
pour ses sessions ; l'interface reçoit `editorUpdate`). Un Mod désactivé
ferme ses sessions (`editorUpdate` avec `closed: true` et `error`).

### Document de graphe (`kind: graph`)

```json
{
  "nodes": [{"id": "a", "x": 40, "y": 40,
             "header": [{"text": "Compte", "bold": true, "italic": true}],
             "sections": [[{"id": "attr:0", "text": "- solde : double", "underline": false,
                            "edit": {"title": "Modifier", "text": "- solde : double"}}]],
             "file": "src/Compte.java", "edit": {"title": "Renommer", "text": "Compte"}}],
  "edges": [{"id": "r0", "from": "b", "to": "a", "line": "solid", "start": "diamond",
             "end": "none", "label": "comptes 0..*", "edit": {"title": "Relation"}}],
  "tools": [{"id": "addClass", "title": "Classe", "icon": "add", "accent": false,
             "tooltip": "…", "needsSelection": false, "prompt": {"title": "Nouvelle classe"}}],
  "edgeKinds": [{"id": "association", "title": "Association"}],
  "create": {"title": "Nouveau nœud"},
  "empty": "Texte affiché quand le graphe est vide."
}
```

`line` : `solid` ou `dashed` ; `start`/`end` : `none`, `arrow`, `triangle`,
`triangle-filled`, `diamond`, `diamond-filled`. Un élément sans `edit` ne se
modifie pas. Couleurs : propriétés `--graph-*` du thème (`.nuis`).

Gestes envoyés dans `edit` : `{kind: "move", node, x, y}`, `{kind: "tool",
tool, selection, at, value}` (`value` : saisie du `prompt`), `{kind:
"connect", from, to, edgeKind}`, `{kind: "delete", node | node+item |
edge}`, `{kind: "edit", node, item?, value}` ou `{kind: "edit", edge,
value}`, `{kind: "create", at, value}` (double-clic sur le fond). Le Mod
renvoie le nouveau document : l'interface ne modifie jamais le modèle
elle-même.

Exemple : l'éditeur UML du Mod Java (`mods/java/src/uml_editor.cpp`,
`docs/mods/uml.md`).

## Mod API 1.6 : interface sans code dans l'IDE

Ce qu'un Mod montrait par du code propre dans l'interface passe par des
contrats génériques. `host.capabilities` contient `window`.

### Questions à l'utilisateur

| Requête (Mod → hôte) | Paramètres | Réponse (null si annulé) |
|---|---|---|
| `window/showQuickPick` | `{title, placeholder, items: [chaîne \| {label, description, detail, picked}], canPickMany, at}` | `{index}` ou `{indices}` |
| `window/showInputBox` | `{title, prompt, value, placeholder, buttons: [libellés]}` | `{value, button}` |
| `window/showOpenDialog` | `{title, folders, defaultPath}` | `{path}` |

`at: "cursor"` ouvre la liste sous le curseur de l'éditeur courant (comme
les actions rapides ; Espace coche en choix multiple), sinon dans un
dialogue avec filtre. L'interface reçoit `prompt` (`promptId`, `kind`,
`mod` et les paramètres) et répond `{"type": "promptResult", promptId,
result}`. Un Mod arrêté a ses questions annulées (`promptClosed`). SDK :
`show_quick_pick`, `show_input_box`, `show_open_dialog` (sans bloquer :
réponse sur le fil de travail).

### Pages en onglet, dossier

- `views[].location: "editor"` : vue `.nuiv` ouverte dans un onglet par la
  notification `view/open {view, title}` (UI : `viewOpen`) ; `view/set` et
  `view/action` comme dans la barre latérale. Un champ texte envoie aussi
  chaque frappe : `view/action` avec `item: "change"` (Entrée : `item` vide).
- `workspace/openFolder {path, file}` (UI : `openFolder`) : ouvre un dossier
  (projet créé), après avoir proposé d'enregistrer les documents modifiés.

### Éditeur, explorateur

- Commandes lancées depuis l'éditeur (raccourci, menu `editor/context`) :
  arguments `[chemin, {line, column, selectedText}]` (depuis 0 ;
  `selectedText` seulement s'il y a une sélection). Le Mod lit le texte avec
  `documents/get` et modifie le document par `documents/applyEdit`
  (permission `fs.write`).
- Clé de contexte `editorHasSelection` (menus « … la sélection »).
- `Ctrl+Espace` est gardé par l'éditeur et passé à la commande de Mod qui le
  déclare (`keybindings`, `ctrl+space`) et dont la clause `when` est vraie.
- Clé de contexte `resourceRole` : `module`, `sources`, `tests`,
  `resources`, `testResources` (d'après `projectLayout`), vide sinon.

### Contributions

- `fileTemplates: [{filePatterns, command}]` : contenu d'un nouveau
  fichier ; la commande reçoit `[{path, root}]` et renvoie `{text}`.
- `projectLayout: {moduleMarkers, sourceRoots, testRoots, resourceRoots,
  testResourceRoots, exclude}` : réuni pour tous les Mods (UI :
  `projectLayout`) ; motifs de dossiers segment par segment (`*`, `?`,
  `{a,b}`), les tests cherchés avant les sources.
- `renameParticipants: [{filePatterns}]` + requête `files/willRename
  {files: [{oldPath, newPath}]}` → `WorkspaceEdit` (ou null). L'interface
  envoie `willRenameFiles` avant de déplacer ou renommer ; le Core réunit
  les modifications des Mods concernés (`{edits, participants}`), avec un
  délai (`timeoutMs`, 10 s par défaut). SDK : `on_will_rename`.
- `debuggers[].entryPoints: {langage: expression}` : ligne qui déclare un
  point d'entrée (icône ▶, fichiers lançables).
- `inlineCompletionProviders: [{command, languages, when}]` : propositions
  en gris pendant la frappe (UI : `inlineCompletionProviders`). Après une
  pause, l'interface appelle la commande du premier fournisseur dont le
  langage (liste vide : tous) et la clause `when` conviennent, avec
  `[{path, language, line, column, prefix, suffix, lineRest, maxTokens}]` ;
  la commande renvoie `{text}` (vide : rien à proposer). Une demande à la
  fois ; une réponse arrivée après une frappe est ignorée. Le Mod règle sa
  clause par ses clés de contexte (`context/set`).

### Désactiver un Mod

`"mods.disabled": [ids]` dans les paramètres, ou `"<id du Mod>": {"enabled":
false}` pour n'importe quel Mod : il n'est pas chargé.

## Mod API 1.7 : services entre Mods, trace, Modèle

`host.capabilities` contient `services` et `trace`.

### Services

Un Mod déclare les services qu'il offre au premier niveau du manifeste :
`"services": {"java.project": "1.0.0"}`. Le nom doit être dans l'espace de
noms du Mod (son identifiant ou le premier segment de ses commandes), sinon
il est ignoré. Les autres Mods ne parlent jamais directement au fournisseur :
tout passe par le Core.

| Requête (Mod → hôte) | Paramètres | Réponse |
|---|---|---|
| `services/call` | `{service, method, params, version}` (`version` : plage semver, `*` par défaut) | résultat du fournisseur |
| `services/list` | `{}` | `[{service, version, mod, state}]` |

Le Core démarre le fournisseur si besoin et lui envoie la requête
`services/handle {service, method, params, caller}`. L'appelant doit avoir
la permission `mod.services` dont la portée `services` contient le service
(motifs `java.*` acceptés) ; un Mod qui s'appelle lui-même n'en a pas
besoin. Erreurs : `-32011` service indisponible (absent, désactivé, version
non servie), `-32010` permission refusée, sinon l'erreur du fournisseur.

SDK : `provide_service(nom, gestionnaire(method, params, caller))`,
`call_service` (bloquant), `call_service_async` (réponse sur le fil de
travail), `list_services`. Deux Mods qui s'appellent l'un l'autre en
bloquant depuis leurs gestionnaires s'interbloquent : utiliser
`call_service_async`.

### Trace du protocole

L'interface envoie `{"type": "setTrace", "mod": id ou "*", "on": bool}` ;
chaque message JSON-RPC entre le Core et le Mod arrive alors en évènement
`{"type": "trace", mod, direction: "out" (vers le Mod) | "in", message}`
(16 000 caractères au plus, 2 000 messages en attente au plus). La variable
d'environnement `EUROPA_MODS_TRACE` (`*` ou identifiants séparés par des
virgules) l'active dès le démarrage. La page Mods de l'interface a un bouton
« Tracer le protocole » ; la trace s'affiche dans le panneau Sortie.

La description d'un Mod (évènement `mods`) donne aussi `pid`, `restarts`,
`services`, `provides`, `dependencies`, `engines`, `trace` et `messages
{sent, received}`.

### Modèle de Mod

`sdk/modele/` est un Mod complet et testé à copier pour en commencer un :
commande, vue `.nuiv`/`.nuis`, paramètre, abonnement à un évènement du Core
et service. Voir `sdk/modele/README.md`.

## Mod API 1.8 : sécurité

`host.capabilities` contient `limits`.

### Portées des permissions

Les portées déclarées sont appliquées, plus seulement journalisées :

| Permission | Portée | Vérifiée pour |
| --- | --- | --- |
| `fs.read`, `fs.write` | `paths` (motifs, `${workspaceFolder}`…) | `fs/*`, `documents/applyEdit` |
| `process.spawn` | `executables` (noms ou motifs, sans extension) | `tasks/run`, tâches de `contributes.tasks`, `languageServers/register`, `entryPoints.languageServers` |
| `commands.execute` | `commands` (motifs) | `commands/execute` vers un autre Mod |
| `mod.services` | `services` (motifs) | `services/call` |

Sans portée, la permission couvre tout. Hors portée, la requête échoue avec
`-32010` et un message « process.spawn ne couvre pas « node » ». Une tâche
contribuée ou un serveur de langage du manifeste hors portée (ou sans
`process.spawn`) est ignoré et signalé dans la sortie.

`network.http` et `secrets` sont déclaratives : un Mod qui ouvre lui-même une
connexion (curl, bibliothèque) n'est pas vu par le Core. Elles servent à
informer l'utilisateur (page Mods) et restent à respecter par le Mod.

### Validation des messages

- Un message de plus de 64 Mio (`Content-Length`) rend le flux invalide :
  le Mod est arrêté et marqué en échec.
- Les `params` d'une requête ou d'une notification d'un Mod doivent être un
  objet (ou absents) : sinon `-32602`, et la notification est ignorée. Un
  identifiant de requête qui n'est ni nombre, ni chaîne, ni `null` donne
  `-32600`.
- Un champ manquant ou du mauvais type dans `params` donne `-32602`
  (« params invalides : … ») au lieu d'une erreur interne.

### Limite de mémoire

Le Core mesure la mémoire résidente de chaque processus de Mod toutes les
deux secondes (Linux `/proc/<pid>/statm`, macOS `proc_pidinfo`, Windows
`WorkingSetSize`). Au-delà de `runtime.maxMemoryMb` (ou de la limite par
défaut de l'hôte, `HostConfig::default_memory_limit_mb`, 0 = aucune), le Mod
est arrêté et marqué en échec, sans relance : « limite mémoire dépassée
(N Mo, limite M Mo) ». Les serveurs et tâches que le Mod lance sont des
processus distincts et ne comptent pas.

La description du Mod (évènement `mods`) donne `limits {maxMemoryMb}` et
`memory {residentMB, peakMB}` ; la page Mods les affiche.

## Débogage

Un Mod déclare ses débogueurs dans `contributes.debuggers` :
`[{type, label, languages, buildCommand}]`. Quand l'interface demande une
session, l'hôte envoie au Mod la requête `debug/resolve`
`{type, path, language, noDebug, workspace}` ; le Mod renvoie :

```json
{
  "adapter": { "command": "/chemin/adaptateur", "args": [], "cwd": "…", "env": {} },
  "request": "launch",
  "name": "Débogage : App",
  "arguments": { "mainClass": "com.acme.App", "noDebug": false }
}
```

L'hôte lance l'adaptateur (Debug Adapter Protocol sur stdin/stdout), envoie
`initialize`, puis `launch` (ou `attach`) avec `arguments` ; à l'évènement
`initialized`, il envoie les points d'arrêt connus puis `configurationDone`.
Une seule session à la fois.

### Vues

```json
{
  "view": "git.changes",
  "message": "Branche main · origin/main ↑1 ↓0",
  "input": { "placeholder": "Message de commit", "action": "commit", "submitLabel": "Valider", "value": "" },
  "actions": [{ "id": "pull", "title": "Tirer", "icon": "pull" }],
  "empty": "Aucune modification.",
  "sections": [
    { "title": "Modifications", "items": [
      { "id": "W:src/a.cpp", "label": "a.cpp", "description": "src", "decoration": "M", "icon": "document",
        "open": true, "actions": [{ "id": "stage", "title": "Indexer", "icon": "add" },
                                   { "id": "discard", "title": "Annuler…", "icon": "delete", "destructive": true }] }
    ] }
  ]
}
```

L'interface dessine la vue avec des widgets natifs : message, champ de saisie
avec son bouton, barre d'actions, sections en listes. Les actions d'un élément
apparaissent sous la liste quand il est sélectionné. `input.value` n'est
appliqué que s'il est présent (pour vider le champ après un commit, par
exemple) : le texte que l'utilisateur tape n'est jamais écrasé sinon. Les
sections vides avec un titre sont masquées.

#### Conversation

Une vue peut afficher une conversation (assistant, discussion) au lieu des
sections : le champ `conversation` remplace `sections`.

```json
{
  "view": "intelligence.chat",
  "message": "llama-server · qwen2.5-coder",
  "actions": [{ "id": "new", "title": "Nouvelle conversation", "icon": "add" }],
  "input": { "placeholder": "Demander à l'assistant…", "action": "ask" },
  "conversation": {
    "empty": "Posez une question sur votre code.",
    "messages": [
      { "role": "user", "title": "Vous", "markdown": "Explique `somme`" },
      { "role": "assistant", "title": "Assistant", "markdown": "**somme** additionne…", "pending": true }
    ]
  }
}
```

Chaque message est rendu en Markdown par des contrôles natifs (texte riche
NativeUI : titres, listes, citations, tableaux, code en ligne et blocs de
code avec boutons Copier et Insérer). Un message `pending` (réponse en cours)
peut être renvoyé à chaque morceau reçu : seul le dernier paragraphe est mis
à jour. Le champ de saisie est en bas ; Entrée envoie `view/action` avec
`item: input.action` et `value`.

Emplacement `views[].location: "aside"` : la vue va dans le volet de droite
(bouton à droite de la barre d'outils, Ctrl+Alt+B), qui reste ouvert à côté
de l'éditeur et du panneau du bas.

Icônes nommées : `document`, `folder`, `branch`, `refresh`, `add`, `remove`,
`delete`, `edit`, `play`, `stop`, `server`, `container`, `image`, `volume`,
`storage`, `network`, `settings`, `search`, `terminal`, `logs`, `code`,
`push`, `pull`, `up`, `down`, `warning`, `error`, `info`, `success`, `check`,
`save`, `build`, `bug`, `extensions`, `activity`, `ai`, `close`.

## Interface ↔ hôte

L'interface (shell Rust) parle à l'hôte par l'API C (`europa_mods_*`) avec des
messages JSON. Elle envoie :

- `{"type": "command", "command", "args", "requestId"}` ;
- `{"type": "viewAction", "view", "item", "action", "value"}` ;
- `{"type": "viewOpened", "view"}`, `{"type": "focus"}` ;
- documents : `{"type": "didOpen", "path", "language", "text"}`,
  `{"type": "didChange", "path", "text"}` (texte complet, envoyé après une
  courte pause de frappe), `{"type": "didSave", "path"}`,
  `{"type": "didClose", "path"}` ;
- requêtes aux serveurs de langage : `{"type": "lsp", "requestId", "path",
  "method", "params"}` (l'hôte ajoute `textDocument` sauf si `params` le
  contient ou si `"document": false`), par exemple `textDocument/completion`,
  `textDocument/definition`, `textDocument/rename`, `textDocument/codeAction` ;
  sans document, `language` ou `server` choisit le serveur
  (`workspace/executeCommand`, `codeAction/resolve`) ;
- débogage : `{"type": "debug", "action": "start", "path", "language",
  "noDebug", "requestId"}`, `{"type": "debug", "action": "stop"}`,
  `{"type": "debug", "action": "setBreakpoints", "path", "breakpoints":
  [{line, condition}]}` (gardés entre les sessions) et requêtes DAP
  `{"type": "dap", "requestId", "command", "arguments"}` (`continue`, `next`,
  `stackTrace`, `scopes`, `variables`, `evaluate`…) ;
- `{"type": "enable" | "disable", "id"}` ;
- espace de travail : `{"type": "setFolders", "folders": [...]}` (dossiers en
  plus du principal : nouveau parcours, Mods et serveurs de langage prévenus
  par `workspace/didChangeWorkspaceFolders`), `{"type": "rescan"}`.

Elle reçoit : `mods` (liste et état des Mods, avec leurs contributions et
`activatedBy`), `workspaceScanned` (`{files, folders, ms, truncated}`),
`view`, `status`, `output`, `log` (stderr d'un Mod), `message`, `open`,
`progress`, `result` (`{requestId, result}` ou `{requestId, error}`),
`diagnostics` (`{server, path, diagnostics}`, positions LSP),
`languageServers` (`{servers: [{id, mod, languages, state, capabilities}]}`),
`applyEdit` (`{server, label, edit}` : `WorkspaceEdit` demandé par un serveur,
à appliquer aux documents ouverts et aux fichiers) et `debug`
(`{event, body}` : évènements DAP de la session, plus `resolving`, `started`,
`capabilities`, `breakpoints` (`{path, breakpoints}` vérifiés) et `ended`).

L'interface colore le texte avec les grammaires de `contributes.languages`
(format décrit dans `mods/web/resources/grammars/README.md`), affiche les
diagnostics dans « Problèmes » et sous forme de soulignés, et propose la
complétion (Ctrl+Espace ou caractères déclencheurs du serveur) et le formatage
(Maj+Alt+F).
