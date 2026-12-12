# Protocole des Mods hors processus (Mod API 1.0)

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
  `.git`…), `onLanguage:<id>`, `onCommand:<id>`, `onView:<id>`. Sans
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
