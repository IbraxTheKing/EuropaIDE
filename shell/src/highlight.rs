//! Coloration syntaxique déclarative, à partir des grammaires fournies par les
//! Mods de langage (`contributes.languages[].grammar`).
//!
//! Une grammaire est une machine à états : chaque état est une liste de règles
//! essayées dans l'ordre à la position courante ; une règle reconnue colore son
//! texte (une classe, ou une par groupe de capture), peut entrer dans un état
//! (`push`) ou en sortir (`pop`). La pile d'états à la fin d'une ligne est
//! celle du début de la suivante : commentaires, chaînes ou balises peuvent
//! couvrir plusieurs lignes. Le format est décrit dans
//! `mods/web/resources/grammars/README.md`.

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use regex::Regex;
use serde_json::Value;

/// Classe d'un morceau de texte, traduite en couleur par le thème de l'éditeur.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Token {
    Comment,
    String,
    Number,
    Keyword,
    Constant,
    Tag,
    Attribute,
    Property,
    Type,
    Function,
    Variable,
    Operator,
    Punctuation,
}

impl Token {
    pub fn parse(s: &str) -> Option<Self> {
        Some(match s {
            "comment" => Self::Comment,
            "string" => Self::String,
            "number" => Self::Number,
            "keyword" => Self::Keyword,
            "constant" => Self::Constant,
            "tag" => Self::Tag,
            "attribute" => Self::Attribute,
            "property" => Self::Property,
            "type" => Self::Type,
            "function" => Self::Function,
            "variable" => Self::Variable,
            "operator" => Self::Operator,
            "punctuation" => Self::Punctuation,
            _ => return None,
        })
    }
}

/// Morceau coloré d'une ligne : octets `[start, end)`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Span {
    pub start: usize,
    pub end: usize,
    pub token: Token,
}

/// Pile d'états (indices dans la grammaire) ; l'état racine est implicite.
pub type Stack = Vec<u16>;

struct Rule {
    re: Regex,
    token: Option<Token>,
    /// Une classe par groupe de capture (prioritaire sur `token`).
    tokens: Vec<Option<Token>>,
    push: Option<u16>,
    pop: bool,
    /// Sort de l'état sans consommer le texte reconnu (il est relu dans
    /// l'état parent).
    reprocess: bool,
}

pub struct Grammar {
    states: Vec<Vec<Rule>>,
}

/// Garde-fou contre les grammaires qui bouclent sans avancer.
const MAX_STEPS_WITHOUT_PROGRESS: usize = 16;
/// Profondeur maximale de la pile d'états.
const MAX_DEPTH: usize = 64;

impl Grammar {
    pub fn parse(text: &str) -> Result<Self, String> {
        let v: Value = serde_json::from_str(text).map_err(|e| e.to_string())?;
        let states = v.get("states").and_then(Value::as_object).ok_or("« states » manquant")?;
        if !states.contains_key("root") {
            return Err("état « root » manquant".into());
        }
        // root d'abord, puis les autres dans l'ordre du fichier.
        let mut names: Vec<&String> = vec![states.keys().find(|k| *k == "root").unwrap()];
        names.extend(states.keys().filter(|k| *k != "root"));
        let index: HashMap<&str, u16> = names.iter().enumerate().map(|(i, n)| (n.as_str(), i as u16)).collect();
        let mut out = Vec::with_capacity(names.len());
        for name in &names {
            let rules = states[*name].as_array().ok_or_else(|| format!("état {name} : liste de règles attendue"))?;
            let mut compiled = Vec::with_capacity(rules.len());
            for r in rules {
                let pattern = r.get("match").and_then(Value::as_str).ok_or_else(|| format!("état {name} : règle sans « match »"))?;
                let re = Regex::new(&format!("^(?:{pattern})")).map_err(|e| format!("état {name} : {e}"))?;
                let push = match r.get("push").and_then(Value::as_str) {
                    Some(p) => Some(*index.get(p).ok_or_else(|| format!("état {name} : état inconnu {p}"))?),
                    None => None,
                };
                compiled.push(Rule {
                    re,
                    token: r.get("token").and_then(Value::as_str).and_then(Token::parse),
                    tokens: r
                        .get("tokens")
                        .and_then(Value::as_array)
                        .map(|a| a.iter().map(|t| t.as_str().and_then(Token::parse)).collect())
                        .unwrap_or_default(),
                    push,
                    pop: r.get("pop").and_then(Value::as_bool).unwrap_or(false),
                    reprocess: r.get("reprocess").and_then(Value::as_bool).unwrap_or(false),
                });
            }
            out.push(compiled);
        }
        Ok(Self { states: out })
    }

    pub fn load(path: &Path) -> Result<Self, String> {
        let text = std::fs::read_to_string(path).map_err(|e| format!("{} : {e}", path.display()))?;
        Self::parse(&text).map_err(|e| format!("{} : {e}", path.display()))
    }

    /// Colore `line` en partant de la pile `stack`, qui devient celle de la
    /// fin de la ligne.
    pub fn tokenize(&self, line: &str, stack: &mut Stack) -> Vec<Span> {
        let mut spans: Vec<Span> = Vec::new();
        let mut push_span = |start: usize, end: usize, token: Token| {
            if start >= end {
                return;
            }
            match spans.last_mut() {
                Some(last) if last.end == start && last.token == token => last.end = end,
                _ => spans.push(Span { start, end, token }),
            }
        };
        let mut pos = 0;
        let mut stalled = 0;
        while pos < line.len() {
            let state = stack.last().copied().unwrap_or(0) as usize;
            let rest = &line[pos..];
            let mut matched = false;
            for rule in &self.states[state] {
                let Some(caps) = rule.re.captures(rest) else { continue };
                let whole = caps.get(0).unwrap();
                let len = if rule.reprocess && rule.pop && !stack.is_empty() { 0 } else { whole.end() };
                if len > 0 {
                    if rule.tokens.is_empty() {
                        if let Some(t) = rule.token {
                            push_span(pos, pos + len, t);
                        }
                    } else {
                        for (i, t) in rule.tokens.iter().enumerate() {
                            if let (Some(t), Some(m)) = (t, caps.get(i + 1)) {
                                push_span(pos + m.start(), pos + m.end(), *t);
                            }
                        }
                    }
                }
                let mut moved = len > 0;
                if rule.pop && !stack.is_empty() {
                    stack.pop();
                    moved = true;
                }
                if let Some(p) = rule.push {
                    if stack.len() < MAX_DEPTH {
                        stack.push(p);
                        moved = true;
                    }
                }
                if !moved || len == 0 {
                    stalled += 1;
                } else {
                    stalled = 0;
                }
                if stalled > MAX_STEPS_WITHOUT_PROGRESS || !moved {
                    break; // la règle n'avance pas : on saute un caractère
                }
                pos += len;
                matched = true;
                break;
            }
            if !matched {
                pos += rest.chars().next().map_or(1, char::len_utf8);
                stalled = 0;
            }
        }
        spans
    }
}

/// Langage contribué par un Mod.
#[derive(Clone, Debug, PartialEq)]
pub struct Language {
    pub id: String,
    pub name: String,
    extensions: Vec<String>,
    filenames: Vec<String>,
    grammar_path: Option<PathBuf>,
}

/// Langages et grammaires de tous les Mods actifs.
#[derive(Default)]
pub struct Languages {
    languages: Vec<Language>,
    grammars: HashMap<PathBuf, Option<Rc<Grammar>>>,
    /// Erreurs de chargement, à journaliser une fois.
    pub errors: Vec<String>,
}

impl Languages {
    /// Reconstruit la liste depuis l'évènement `mods` de l'hôte
    /// (`contributes.languages` et dossier de chaque Mod).
    pub fn set_from_mods(&mut self, mods: &[Value]) {
        let mut out = Vec::new();
        for m in mods {
            if m.get("state").and_then(Value::as_str) == Some("disabled") {
                continue;
            }
            let dir = PathBuf::from(m.get("dir").and_then(Value::as_str).unwrap_or_default());
            let Some(langs) = m.pointer("/contributes/languages").and_then(Value::as_array) else { continue };
            for l in langs {
                let Some(id) = l.get("id").and_then(Value::as_str) else { continue };
                let strings = |k: &str| -> Vec<String> {
                    l.get(k).and_then(Value::as_array).map(|a| a.iter().filter_map(Value::as_str).map(str::to_lowercase).collect()).unwrap_or_default()
                };
                let name = l.pointer("/aliases/0").and_then(Value::as_str).unwrap_or(id).to_string();
                out.push(Language {
                    id: id.to_string(),
                    name,
                    extensions: strings("extensions"),
                    filenames: strings("filenames"),
                    grammar_path: l.get("grammar").and_then(Value::as_str).map(|g| dir.join(g)),
                });
            }
        }
        self.languages = out;
    }

    /// Langage contribué pour `path` : nom de fichier exact d'abord, puis
    /// extension.
    pub fn for_path(&self, path: &Path) -> Option<&Language> {
        let name = path.file_name()?.to_string_lossy().to_lowercase();
        self.languages
            .iter()
            .find(|l| l.filenames.contains(&name))
            .or_else(|| self.languages.iter().find(|l| l.extensions.iter().any(|e| name.ends_with(e.as_str()))))
    }

    /// Grammaire de `path` (chargée une fois, partagée entre les éditeurs).
    pub fn grammar_for(&mut self, path: &Path) -> Option<Rc<Grammar>> {
        let gp = self.for_path(path)?.grammar_path.clone()?;
        if let Some(g) = self.grammars.get(&gp) {
            return g.clone();
        }
        let g = match Grammar::load(&gp) {
            Ok(g) => Some(Rc::new(g)),
            Err(e) => {
                self.errors.push(format!("Grammaire illisible : {e}"));
                None
            }
        };
        self.grammars.insert(gp, g.clone());
        g
    }
}

/// Cache de coloration d'un document : pile d'états au début de chaque ligne,
/// valable jusqu'à la première ligne modifiée.
pub struct Highlighter {
    grammar: Rc<Grammar>,
    /// `starts[i]` : pile au début de la ligne `i` (toujours au moins une).
    starts: Vec<Stack>,
}

impl Highlighter {
    pub fn new(grammar: Rc<Grammar>) -> Self {
        Self { grammar, starts: vec![Stack::new()] }
    }

    /// Le texte a changé à partir de la ligne `line`.
    pub fn invalidate_from(&mut self, line: usize) {
        self.starts.truncate((line + 1).max(1));
    }

    /// Couleurs de la ligne `l`, en colorant d'abord les lignes précédentes
    /// qui ne le sont pas encore. `line_text(i)` donne le texte de la ligne i.
    pub fn line<'a>(&mut self, l: usize, mut line_text: impl FnMut(usize) -> &'a str) -> Vec<Span> {
        while self.starts.len() <= l {
            let i = self.starts.len() - 1;
            let mut st = self.starts[i].clone();
            self.grammar.tokenize(line_text(i), &mut st);
            self.starts.push(st);
        }
        let mut st = self.starts[l].clone();
        self.grammar.tokenize(line_text(l), &mut st)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn grammar_dir() -> PathBuf {
        PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../mods/web/resources/grammars")
    }

    fn colored<'a>(line: &'a str, spans: &[Span]) -> Vec<(&'a str, Token)> {
        spans.iter().map(|s| (&line[s.start..s.end], s.token)).collect()
    }

    #[test]
    fn css_rules_values_and_comments() {
        let g = Grammar::load(&grammar_dir().join("css.grammar.json")).unwrap();
        let mut st = Stack::new();
        let line = ".btn > a:hover { color: #fff; margin: 0 4px !important; }";
        let got = colored(line, &g.tokenize(line, &mut st));
        assert!(got.contains(&(".btn", Token::Type)));
        assert!(got.contains(&(":hover", Token::Keyword)));
        assert!(got.contains(&("color", Token::Property)));
        assert!(got.contains(&("#fff", Token::Constant)));
        assert!(got.contains(&("4px", Token::Number)));
        assert!(got.contains(&("!important", Token::Keyword)));
        assert!(st.is_empty(), "retour à la racine : {st:?}");

        // Commentaire sur plusieurs lignes.
        let mut st = Stack::new();
        g.tokenize("a { /* début", &mut st);
        let line = "fin */ color: red }";
        let got = colored(line, &g.tokenize(line, &mut st));
        assert_eq!(got[0], ("fin */", Token::Comment));
        assert!(got.contains(&("color", Token::Property)));
        assert!(st.is_empty());
    }

    #[test]
    fn typescript_keywords_types_and_template_literals() {
        let dir = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../mods/typescript/resources/grammars");
        let g = Grammar::load(&dir.join("typescript.grammar.json")).unwrap();
        let mut st = Stack::new();
        let line = "export async function load(id: number): Promise<User> { return api.get(`/u/${id}`) }";
        let got = colored(line, &g.tokenize(line, &mut st));
        assert!(got.contains(&("export", Token::Keyword)));
        assert!(got.contains(&("load", Token::Function)));
        assert!(got.contains(&("number", Token::Type)));
        assert!(got.contains(&("Promise", Token::Type)));
        assert!(got.contains(&("get", Token::Function)));
        assert!(got.contains(&("`/u/", Token::String)));
        assert!(st.is_empty(), "retour à la racine : {st:?}");

        // Gabarit sur plusieurs lignes, avec des accolades dans ${…}.
        let mut st = Stack::new();
        g.tokenize("const s = `a ${ {x: 1}.x } b", &mut st);
        assert!(!st.is_empty());
        let got = colored("fin` + 1", &g.tokenize("fin` + 1", &mut st));
        assert_eq!(got[0], ("fin`", Token::String));
        assert!(st.is_empty());

        let js = Grammar::load(&dir.join("javascript.grammar.json")).unwrap();
        let mut st = Stack::new();
        let line = "const n = 0x1F; // interface";
        let got = colored(line, &js.tokenize(line, &mut st));
        assert!(got.contains(&("0x1F", Token::Number)));
        assert!(got.contains(&("// interface", Token::Comment)));
    }

    #[test]
    fn html_tags_and_attributes_across_lines() {
        let g = Grammar::load(&grammar_dir().join("html.grammar.json")).unwrap();
        let mut st = Stack::new();
        let l1 = "<!DOCTYPE html><a href=\"x.html\"";
        let got = colored(l1, &g.tokenize(l1, &mut st));
        assert!(got.contains(&("<!DOCTYPE html>", Token::Keyword)));
        assert!(got.contains(&("a", Token::Tag)));
        assert!(got.contains(&("href", Token::Attribute)));
        assert!(got.contains(&("\"x.html\"", Token::String)));
        assert!(!st.is_empty(), "toujours dans la balise");
        let l2 = "   class='y'>texte &amp; <!-- note -->";
        let got = colored(l2, &g.tokenize(l2, &mut st));
        assert!(got.contains(&("class", Token::Attribute)));
        assert!(got.contains(&("&amp;", Token::Constant)));
        assert!(got.contains(&("<!-- note -->", Token::Comment)));
        assert!(st.is_empty());
    }

    #[test]
    fn json_keys_and_values() {
        let g = Grammar::load(&grammar_dir().join("json.grammar.json")).unwrap();
        let mut st = Stack::new();
        let line = r#"{ "id": "a\"b", "n": -1.5e3, "ok": true, "x": null } // c"#;
        let got = colored(line, &g.tokenize(line, &mut st));
        assert!(got.contains(&("\"id\"", Token::Property)), "{got:?}");
        assert!(got.contains(&("\"a\\\"b\"", Token::String)), "{got:?}");
        assert!(got.contains(&("-1.5e3", Token::Number)), "{got:?}");
        assert!(got.contains(&("true", Token::Constant)), "{got:?}");
        assert!(got.contains(&("// c", Token::Comment)), "{got:?}");
    }

    #[test]
    fn bad_rules_never_hang() {
        let g = Grammar::parse(r#"{"states":{"root":[{"match":"","push":"a"},{"match":"x*","token":"keyword"}],"a":[{"match":"","pop":true,"reprocess":true}]}}"#).unwrap();
        let mut st = Stack::new();
        let spans = g.tokenize("éxx y", &mut st);
        assert!(spans.len() <= 2);
        assert!(Grammar::parse(r#"{"states":{"other":[]}}"#).is_err());
        assert!(Grammar::parse(r#"{"states":{"root":[{"match":"(","token":"x"}]}}"#).is_err());
    }

    #[test]
    fn cache_follows_edits() {
        let g = Rc::new(Grammar::load(&grammar_dir().join("css.grammar.json")).unwrap());
        let mut lines = vec!["a {".to_string(), "color: red;".to_string(), "}".to_string()];
        let mut h = Highlighter::new(g);
        let spans = h.line(1, |i| lines[i].as_str());
        assert_eq!(spans[0].token, Token::Property);
        // La première ligne devient un commentaire ouvert : la suite change.
        lines[0] = "/* a {".into();
        h.invalidate_from(0);
        let spans = h.line(1, |i| lines[i].as_str());
        assert_eq!(spans, vec![Span { start: 0, end: 11, token: Token::Comment }]);
    }

    #[test]
    fn languages_from_mods() {
        let mods: Vec<Value> = vec![serde_json::json!({
            "id": "com.europaide.web", "state": "inactive",
            "dir": grammar_dir().join("../..").to_string_lossy(),
            "contributes": {"languages": [
                {"id": "json", "aliases": ["JSON"], "extensions": [".json"], "grammar": "resources/grammars/json.grammar.json"},
                {"id": "jsonc", "extensions": [".jsonc"], "filenames": ["tsconfig.json"], "grammar": "resources/grammars/json.grammar.json"}
            ]}
        })];
        let mut l = Languages::default();
        l.set_from_mods(&mods);
        assert_eq!(l.for_path(Path::new("/w/a.JSON")).unwrap().id, "json");
        assert_eq!(l.for_path(Path::new("/w/tsconfig.json")).unwrap().id, "jsonc");
        assert!(l.for_path(Path::new("/w/a.rs")).is_none());
        let a = l.grammar_for(Path::new("a.json")).unwrap();
        let b = l.grammar_for(Path::new("b.jsonc")).unwrap();
        assert!(Rc::ptr_eq(&a, &b), "grammaire partagée");
        assert!(l.errors.is_empty());
    }
}
