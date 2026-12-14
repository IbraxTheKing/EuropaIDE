# Mode UML (édition Java/Kotlin)

Les diagrammes de classes sont des fichiers `*.uml.json`, rangés par défaut
dans `.europaide/diagrams/` de l'espace de travail. EuropaIDE les ouvre dans
l'éditeur de graphes générique de l'interface (et non en texte) : le Mod
Java les déclare dans `contributes.customEditors` (Mod API 1.5) et garde
tout le sens UML (`mods/java/src/uml_editor.cpp`) ; l'interface ne fait que
dessiner le graphe et renvoyer les gestes.

## Format

```json
{
  "version": 1,
  "module": "app",
  "classes": [
    {
      "id": "com.acme.Compte", "name": "Compte", "package": "com.acme",
      "kind": "abstract", "language": "java",
      "extends": [], "implements": ["Payable"],
      "attributes": [{"name": "solde", "type": "double", "visibility": "-", "static": false, "final": false}],
      "operations": [{"name": "deposer", "returnType": "void", "visibility": "+",
                      "parameters": [{"name": "montant", "type": "double"}], "abstract": false, "static": false}],
      "literals": [],
      "file": "app/src/main/java/com/acme/Compte.java",
      "x": 60, "y": 40
    }
  ],
  "relations": [
    {"from": "com.acme.Client", "to": "com.acme.Compte", "kind": "aggregation", "label": "comptes", "multiplicity": "0..*"}
  ]
}
```

- `kind` d'une classe : `class`, `abstract`, `interface`, `enum`, `record`,
  `annotation`, `data`, `object` ; `language` : `java` ou `kotlin`.
- `visibility` : `+` public, `-` private, `#` protected, `~` package (ou
  `internal` en Kotlin).
- `kind` d'une relation : `extends`, `implements`, `association`,
  `aggregation` (losange creux côté `from`), `composition` (losange plein côté
  `from`), `dependency`.
- `module` : dossier du module (relatif à l'espace de travail) où sont créées
  les nouvelles classes et d'où le code est relu.
- `file` : source de la classe, rempli à la relecture du code.

## Dans l'éditeur

- Barre d'outils : ajouter une classe, une interface, une énumération, un
  attribut ou une opération (à la classe sélectionnée), choisir le genre de
  relation puis « Relier » (classe de départ, puis d'arrivée), supprimer.
- Double-clic : sur le fond, nouvelle classe ; sur un nom, renommer ; sur un
  membre, le modifier en syntaxe UML (`- solde : double`,
  `+ payer(montant: double) : boolean`, `static`/`abstract` acceptés ; vide
  pour supprimer) ; sur une relation, rôle et multiplicité.
- Ctrl+double-clic sur une classe : ouvrir son fichier source.
- Glisser une classe pour la déplacer (grille de 10 px) ; Maj+glisser ou
  bouton du milieu sur le fond pour faire défiler.
- Ctrl+S enregistre le diagramme.

## Code ↔ diagramme

Le Mod Java (`com.europaide.java`) fournit :

- `uml.extract` (« Relire le code ») : lit les `.java` et `.kt` du module,
  déduit héritages et associations des attributs, garde les positions et les
  classes du diagramme pas encore générées ; les nouvelles classes sont
  placées sous les autres.
- `uml.generate` (« Générer le code ») : crée les classes absentes (dossier du
  package, déclaration `package`, imports) et complète les classes existantes
  avec les attributs et opérations qui leur manquent ; rien n'est supprimé.
- `uml.export` (« PlantUML ») : écrit le diagramme en `.puml` à côté du
  fichier.
- `uml.openProject` (vue « Projets Java ») : crée ou ouvre le diagramme d'un
  module à partir de son code.
