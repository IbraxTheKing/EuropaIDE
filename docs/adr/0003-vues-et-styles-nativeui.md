# ADR 0003 : interface décrite en vues `.nuiv` et styles `.nuis`

- Date : 2026-12-14
- Statut : accepté (demande d'Ibrahim)

## Contexte

L'interface (crate `europa-shell`) construisait chaque widget en Rust, avec
marges, espacements et tons écrits en dur. Changer l'apparence demandait de
recompiler, et l'utilisateur ne pouvait rien personnaliser.

## Décision

NativeUI gagne deux langages (référence :
`external/nativeui/docs/vues-et-styles.md`) :

- **`.nuiv`** : balisage de la structure (widgets natifs, ids, classes,
  emplacements `<Slot>` remplis depuis Rust, `action="…"` des boutons) ;
- **`.nuis`** : feuille de style qui règle les propriétés natives (marges,
  typographie et tons du système, matériau, couleurs), avec blocs
  `@platform` et `@scheme dark`, variables et propriétés personnalisées.

Rien n'est dessiné par NativeUI : chaque élément reste un contrôle de l'OS.

Dans EuropaIDE :

| Fichier | Contenu |
| --- | --- |
| `shell/ui/workbench.nuiv` | fenêtre : barre d'activité, volets, barre d'état |
| `shell/ui/sidebar.nuiv` | barre latérale et ses pages |
| `shell/ui/panel.nuiv` | panneau du bas et ses pages |
| `shell/ui/europaide.nuis` | apparence compacte + couleurs de l'éditeur (`--editor-*`, `--syntax-*`) |
| `<config>/theme.nuis` | thème de l'utilisateur, appliqué après, rechargé à l'enregistrement |
| `shell/ui/theme-exemple.nuis` | exemple de thème à copier |

Les fichiers sont embarqués dans l'exécutable (`include_ui!`) ;
`NATIVEUI_HOT_RELOAD=1` les relit depuis le dépôt et les surveille.

## Conséquences

- Le comportement reste en Rust : `view.get::<Label>("branch")`.
- Une propriété réglée par le code l'emporte sur le style : les états
  dynamiques (bouton visible, ton d'erreur) ne sont pas écrasés.
- Les widgets créés dynamiquement (boutons de Mods, titres de vues)
  reçoivent une classe (`.activity`, `.status-item`, `.explorer-tool`,
  `.view-heading`, `.note`) au lieu d'un style en dur.
- Reste en Rust pour l'instant : page d'accueil, vues des Mods, débogueur,
  diagramme UML (couleurs encore en dur).
