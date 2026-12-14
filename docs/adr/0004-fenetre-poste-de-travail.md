# ADR 0004 — Fenêtre « Poste de travail » et apparence commune

Date : 2026-12-14 — statut : accepté (choix d'ib - IbraxTheKing parmi trois maquettes NativeUI).

## Contexte

L'ancienne fenêtre reprenait la disposition d'un éditeur de texte : grande
barre de titre avec trois icônes, barre d'activité, panneau du bas à onglets
segmentés qui ressemblait à une page de réglages, configuration d'exécution
cachée dans la barre d'état. Les icônes et polices changeaient d'un OS à
l'autre.

## Décision

- **Disposition « Poste de travail »** (`shell/ui/workbench.nuiv`) : barre
  d'outils (projet, branche, fichier exécuté, Exécuter / Déboguer / Arrêter /
  Construire, Aller au fichier) ; à gauche, sélecteur de vue + barre latérale
  au-dessus du volet **Structure** (symboles LSP du document courant) ; au
  centre les éditeurs ; en bas le panneau Terminal / Sortie / Références /
  Débogage, avec les **Problèmes** toujours visibles à droite.
- **Même apparence sur tous les OS** : icônes Phosphor embarquées par
  NativeUI (`IconSet::Bundled`), polices Inter (interface) et JetBrains Mono
  (éditeur, terminal, UML) livrées dans `shell/fonts` (OFL). Les contrôles
  restent natifs.
- **Thèmes** `shell/ui/themes/` : Ardoise (par défaut, sombre), Graphite, Lin,
  en clair ou sombre ; menu Affichage › Thème, choix gardé dans
  `appearance.json` du dossier de configuration. Ils colorent les surfaces,
  l'éditeur (`--editor-*`, `--syntax-*`), le terminal (`--terminal-*`) et les
  diagrammes UML (`--graph-*`).

## Conséquences

- Les commandes Construire / Exécuter / Arrêter et la recherche quittent la
  barre de titre native : elles sont dans la barre d'outils de la vue.
- WinUI et AppKit n'ont été vérifiés qu'à la compilation ; à valider sur
  Windows et macOS (polices chargées, icônes, police de l'interface).
- À venir : deux groupes d'éditeurs côte à côte (« Ouvrir à droite »).
