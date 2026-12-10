# Grammaires de coloration

Format lu par l'interface d'EuropaIDE (`shell/src/highlight.rs`) : des états,
chacun une liste de règles essayées dans l'ordre à la position courante.

```json
{
  "states": {
    "root": [
      { "match": "/\\*", "token": "comment", "push": "comment" },
      { "match": "([\\w-]+)(\\s*)(:)", "tokens": ["property", null, "punctuation"] }
    ],
    "comment": [
      { "match": "\\*/", "token": "comment", "pop": true },
      { "match": "[^*]+|\\*", "token": "comment" }
    ]
  }
}
```

- `match` : expression régulière (syntaxe du crate Rust `regex`, sans
  lookahead), ancrée à la position courante ;
- `token` : classe du texte reconnu, ou `tokens` : une classe par groupe ;
- `push` : entre dans un état (jusqu'à `pop`) ; l'état se poursuit sur les
  lignes suivantes (commentaires, chaînes, balises sur plusieurs lignes) ;
- `pop` avec `reprocess: true` : sort de l'état sans consommer le texte, qui
  est relu dans l'état parent (fin d'une valeur CSS sur `}`).

Le texte qu'aucune règle ne reconnaît garde la couleur par défaut.

Classes : `comment`, `string`, `number`, `keyword`, `constant`, `tag`,
`attribute`, `property`, `type`, `function`, `variable`, `operator`,
`punctuation`.
