//! Conversions entre le protocole LSP (positions en unités UTF-16, JSON) et
//! l'éditeur (positions en octets UTF-8 dans la ligne).

use serde_json::{json, Value};

use crate::core_ffi::Pos;

/// Colonne UTF-16 → octet dans `line` (bornée à la fin de la ligne).
pub fn utf16_to_byte(line: &str, col16: usize) -> usize {
    let mut units = 0;
    for (i, c) in line.char_indices() {
        if units >= col16 {
            return i;
        }
        units += c.len_utf16();
    }
    line.len()
}

/// Octet dans `line` → colonne UTF-16.
pub fn byte_to_utf16(line: &str, byte: usize) -> usize {
    line[..byte.min(line.len())].chars().map(char::len_utf16).sum()
}

pub fn from_pos(p: Pos, line: &str) -> Value {
    json!({"line": p.line, "character": byte_to_utf16(line, p.column)})
}

/// Gravité LSP : 1 erreur, 2 avertissement, 3 information, 4 indice.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Severity {
    Error = 1,
    Warning = 2,
    Information = 3,
    Hint = 4,
}

impl Severity {
    pub fn from_lsp(v: Option<u64>) -> Self {
        match v {
            Some(2) => Self::Warning,
            Some(3) => Self::Information,
            Some(4) => Self::Hint,
            _ => Self::Error,
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            Self::Error => "erreur",
            Self::Warning => "avertissement",
            Self::Information => "info",
            Self::Hint => "indice",
        }
    }
}

/// Diagnostic tel que reçu (positions LSP brutes : le document a pu changer).
#[derive(Clone, Debug, PartialEq)]
pub struct Diagnostic {
    pub line: usize,
    pub character: usize,
    pub end_line: usize,
    pub end_character: usize,
    pub severity: Severity,
    pub message: String,
    pub source: String,
}

pub fn parse_diagnostics(v: &Value) -> Vec<Diagnostic> {
    let Some(arr) = v.as_array() else { return Vec::new() };
    let n = |d: &Value, p: &str| d.pointer(p).and_then(Value::as_u64).unwrap_or(0) as usize;
    let mut out: Vec<Diagnostic> = arr
        .iter()
        .map(|d| Diagnostic {
            line: n(d, "/range/start/line"),
            character: n(d, "/range/start/character"),
            end_line: n(d, "/range/end/line"),
            end_character: n(d, "/range/end/character"),
            severity: Severity::from_lsp(d.get("severity").and_then(Value::as_u64)),
            message: d.get("message").and_then(Value::as_str).unwrap_or_default().to_string(),
            source: d.get("source").and_then(Value::as_str).unwrap_or_default().to_string(),
        })
        .collect();
    out.sort_by_key(|d| (d.line, d.character));
    out
}

/// Modification de texte LSP (`TextEdit`), positions LSP brutes.
#[derive(Clone, Debug, PartialEq)]
pub struct TextEdit {
    pub start: (usize, usize),
    pub end: (usize, usize),
    pub text: String,
}

pub fn parse_text_edit(v: &Value) -> Option<TextEdit> {
    // `InsertReplaceEdit` : on garde la plage `replace`, comme VS Code.
    let range = v.get("range").or_else(|| v.get("replace"))?;
    let n = |p: &str| range.pointer(p).and_then(Value::as_u64).map(|x| x as usize);
    Some(TextEdit {
        start: (n("/start/line")?, n("/start/character")?),
        end: (n("/end/line")?, n("/end/character")?),
        text: v.get("newText")?.as_str()?.to_string(),
    })
}

pub fn parse_text_edits(v: &Value) -> Vec<TextEdit> {
    v.as_array().map(|a| a.iter().filter_map(parse_text_edit).collect()).unwrap_or_default()
}

/// Élément de complétion.
#[derive(Clone, Debug, PartialEq)]
pub struct CompletionItem {
    pub label: String,
    pub detail: String,
    pub kind: u64,
    /// Texte servant au filtrage (`filterText`, sinon `label`).
    pub filter: String,
    pub sort: String,
    /// Texte inséré (`textEdit.newText`, `insertText` ou `label`).
    pub insert: String,
    pub snippet: bool,
    /// Plage remplacée (positions LSP brutes), si le serveur en donne une.
    pub edit: Option<TextEdit>,
}

/// `CompletionItem[]` ou `CompletionList`.
pub fn parse_completion(v: &Value) -> Vec<CompletionItem> {
    let arr = v.get("items").unwrap_or(v);
    let Some(arr) = arr.as_array() else { return Vec::new() };
    let mut out: Vec<CompletionItem> = arr
        .iter()
        .filter_map(|i| {
            let label = i.get("label")?.as_str()?.to_string();
            let s = |k: &str| i.get(k).and_then(Value::as_str).map(str::to_string);
            let edit = i.get("textEdit").and_then(parse_text_edit);
            let insert = edit.as_ref().map(|e| e.text.clone()).or_else(|| s("insertText")).unwrap_or_else(|| label.clone());
            Some(CompletionItem {
                detail: s("detail").unwrap_or_default(),
                kind: i.get("kind").and_then(Value::as_u64).unwrap_or(0),
                filter: s("filterText").unwrap_or_else(|| label.clone()),
                sort: s("sortText").unwrap_or_else(|| label.clone()),
                snippet: i.get("insertTextFormat").and_then(Value::as_u64) == Some(2),
                insert,
                edit,
                label,
            })
        })
        .collect();
    out.sort_by(|a, b| a.sort.cmp(&b.sort));
    out
}

/// Développe un snippet LSP en texte simple : les marques `$1`, `${1:texte}`,
/// `${1|a,b|}` et `$0` sont remplacées par leur texte par défaut. Renvoie le
/// texte et l'octet où placer le curseur (`$0`, sinon le premier champ, sinon
/// la fin).
pub fn expand_snippet(s: &str) -> (String, usize) {
    let mut out = String::new();
    let mut first_field: Option<(u32, usize)> = None;
    let mut final_cursor = None;
    let b = s.as_bytes();
    let mut i = 0;
    let note = |n: u32, at: usize, first: &mut Option<(u32, usize)>, fin: &mut Option<usize>| {
        if n == 0 {
            *fin = Some(at);
        } else if first.is_none_or(|(m, _)| n < m) {
            *first = Some((n, at));
        }
    };
    while i < b.len() {
        match b[i] {
            b'\\' if i + 1 < b.len() && matches!(b[i + 1], b'$' | b'}' | b'\\') => {
                out.push(b[i + 1] as char);
                i += 2;
            }
            b'$' if i + 1 < b.len() && b[i + 1].is_ascii_digit() => {
                let mut j = i + 1;
                while j < b.len() && b[j].is_ascii_digit() {
                    j += 1;
                }
                let n: u32 = s[i + 1..j].parse().unwrap_or(0);
                note(n, out.len(), &mut first_field, &mut final_cursor);
                i = j;
            }
            b'$' if i + 1 < b.len() && b[i + 1] == b'{' => {
                // ${n}, ${n:défaut}, ${n|a,b|} ; les champs imbriqués sont aplatis.
                let mut j = i + 2;
                while j < b.len() && b[j].is_ascii_digit() {
                    j += 1;
                }
                let n: u32 = s[i + 2..j].parse().unwrap_or(0);
                note(n, out.len(), &mut first_field, &mut final_cursor);
                let mut depth = 1;
                let mut k = j;
                while k < b.len() && depth > 0 {
                    match b[k] {
                        b'{' => depth += 1,
                        b'}' => depth -= 1,
                        _ => {}
                    }
                    k += 1;
                }
                let inner = &s[j..k.saturating_sub(1).max(j)];
                if let Some(d) = inner.strip_prefix(':') {
                    out.push_str(&expand_snippet(d).0);
                } else if let Some(c) = inner.strip_prefix('|') {
                    out.push_str(c.trim_end_matches('|').split(',').next().unwrap_or_default());
                }
                i = k;
            }
            _ => {
                let c = s[i..].chars().next().unwrap();
                out.push(c);
                i += c.len_utf8();
            }
        }
    }
    let cursor = final_cursor.or(first_field.map(|(_, at)| at)).unwrap_or(out.len());
    (out, cursor)
}

/// Correspondance floue : les caractères de `query` apparaissent dans l'ordre
/// dans `text` (sans tenir compte de la casse). Renvoie un score (plus petit
/// = meilleur) ou `None`.
pub fn fuzzy_score(query: &str, text: &str) -> Option<u32> {
    if query.is_empty() {
        return Some(0);
    }
    let q = query.to_lowercase();
    let t = text.to_lowercase();
    if t.starts_with(&q) {
        return Some(if text.starts_with(query) { 0 } else { 1 });
    }
    // Initiales et débuts de mots : « gBN » → getBeanName, « bgc » →
    // background-color, « str » → to_string.
    let tc: Vec<char> = text.chars().collect();
    let boundary = |i: usize| {
        i == 0 || matches!(tc[i - 1], '_' | '-' | '.' | '$' | ':' | '/') || (tc[i].is_uppercase() && tc[i - 1].is_lowercase()) || (tc[i].is_ascii_digit() && !tc[i - 1].is_ascii_digit())
    };
    if acronym_match(&q, &tc, &boundary) {
        return Some(3);
    }
    if let Some(at) = t.find(&q) {
        let at = t[..at].chars().count();
        return Some(if boundary(at) { 4 } else { 6 });
    }
    let mut it = t.chars().enumerate();
    let mut gaps = 0u32;
    let mut last = None;
    for qc in q.chars() {
        loop {
            let (i, c) = it.next()?;
            if c == qc {
                if let Some(l) = last {
                    if i > l + 1 {
                        gaps += 1;
                    }
                }
                last = Some(i);
                break;
            }
        }
    }
    Some(10 + gaps)
}

/// Chaque caractère de `q` (en minuscules) commence un mot de `text`, ou
/// prolonge le précédent (« gebe » → getBean).
fn acronym_match(q: &str, tc: &[char], boundary: &dyn Fn(usize) -> bool) -> bool {
    fn go(q: &[char], tc: &[char], i: usize, boundary: &dyn Fn(usize) -> bool, depth: u32) -> bool {
        let Some((&c, rest)) = q.split_first() else { return true };
        if depth > 64 {
            return false;
        }
        // Prolonger le mot en cours…
        if i < tc.len() && tc[i].to_lowercase().eq(std::iter::once(c)) && go(rest, tc, i + 1, boundary, depth + 1) {
            return true;
        }
        // …ou sauter au début d'un mot suivant.
        (i + 1..tc.len()).filter(|&j| boundary(j) && tc[j].to_lowercase().eq(std::iter::once(c))).any(|j| go(rest, tc, j + 1, boundary, depth + 1))
    }
    let q: Vec<char> = q.chars().collect();
    // Le premier caractère doit commencer le texte ou un mot.
    (0..tc.len()).filter(|&j| boundary(j) && tc[j].to_lowercase().eq(std::iter::once(q[0]))).any(|j| go(&q[1..], tc, j + 1, boundary, 0))
}

/// `CompletionList.isIncomplete` : la liste doit être redemandée à la frappe.
pub fn completion_incomplete(v: &Value) -> bool {
    v.get("isIncomplete").and_then(Value::as_bool).unwrap_or(false)
}

/// Chemin → URI `file://` (même encodage que l'hôte : `C:\\x` → `file:///C:/x`).
#[cfg(test)]
pub fn path_to_uri(path: &std::path::Path) -> String {
    let mut p = path.to_string_lossy().replace('\\', "/");
    if !p.starts_with('/') {
        p.insert(0, '/');
    }
    let mut out = String::from("file://");
    for b in p.bytes() {
        if b.is_ascii_alphanumeric() || b"/-._~:".contains(&b) {
            out.push(b as char);
        } else {
            out.push_str(&format!("%{b:02X}"));
        }
    }
    out
}

/// URI `file://` → chemin (décodage pour cent ; `/C:/…` → `C:/…` sous Windows).
pub fn uri_to_path(uri: &str) -> Option<std::path::PathBuf> {
    let rest = uri.strip_prefix("file://")?;
    let bytes = rest.as_bytes();
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i] == b'%' && i + 2 < bytes.len() {
            if let Some(b) = std::str::from_utf8(&bytes[i + 1..i + 3]).ok().and_then(|h| u8::from_str_radix(h, 16).ok()) {
                out.push(b);
                i += 3;
                continue;
            }
        }
        out.push(bytes[i]);
        i += 1;
    }
    let mut s = String::from_utf8_lossy(&out).into_owned();
    // file:///C:/x → C:/x ; file://serveur/partage reste tel quel.
    let b = s.as_bytes();
    if b.len() >= 3 && b[0] == b'/' && b[2] == b':' && b[1].is_ascii_alphabetic() {
        s.remove(0);
    }
    Some(std::path::PathBuf::from(s))
}

/// Emplacement (`Location` ou `LocationLink`) : URI et position de début.
#[derive(Clone, Debug, PartialEq)]
pub struct Location {
    pub uri: String,
    pub line: usize,
    pub character: usize,
}

/// `Location | Location[] | LocationLink[] | null`.
pub fn parse_locations(v: &Value) -> Vec<Location> {
    let one = |l: &Value| -> Option<Location> {
        let uri = l.get("uri").or_else(|| l.get("targetUri"))?.as_str()?.to_string();
        let range = l.get("range").or_else(|| l.get("targetSelectionRange")).or_else(|| l.get("targetRange"))?;
        Some(Location {
            uri,
            line: range.pointer("/start/line")?.as_u64()? as usize,
            character: range.pointer("/start/character")?.as_u64()? as usize,
        })
    };
    match v {
        Value::Array(a) => a.iter().filter_map(one).collect(),
        Value::Object(_) => one(v).into_iter().collect(),
        _ => Vec::new(),
    }
}

/// Opération d'un `WorkspaceEdit`, dans l'ordre où l'appliquer.
#[derive(Clone, Debug, PartialEq)]
pub enum EditOp {
    Text { uri: String, edits: Vec<TextEdit> },
    Create { uri: String, overwrite: bool },
    Rename { old_uri: String, new_uri: String },
    Delete { uri: String },
}

/// `WorkspaceEdit` : `documentChanges` (prioritaires) ou `changes`.
pub fn parse_workspace_edit(v: &Value) -> Vec<EditOp> {
    let mut out = Vec::new();
    if let Some(dc) = v.get("documentChanges").and_then(Value::as_array) {
        for c in dc {
            let s = |k: &str| c.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
            match c.get("kind").and_then(Value::as_str) {
                Some("create") => out.push(EditOp::Create {
                    uri: s("uri"),
                    overwrite: c.pointer("/options/overwrite").and_then(Value::as_bool).unwrap_or(false),
                }),
                Some("rename") => out.push(EditOp::Rename { old_uri: s("oldUri"), new_uri: s("newUri") }),
                Some("delete") => out.push(EditOp::Delete { uri: s("uri") }),
                _ => {
                    let uri = c.pointer("/textDocument/uri").and_then(Value::as_str).unwrap_or_default().to_string();
                    out.push(EditOp::Text { uri, edits: parse_text_edits(c.get("edits").unwrap_or(&Value::Null)) });
                }
            }
        }
        return out;
    }
    if let Some(ch) = v.get("changes").and_then(Value::as_object) {
        for (uri, edits) in ch {
            out.push(EditOp::Text { uri: uri.clone(), edits: parse_text_edits(edits) });
        }
    }
    out
}

/// Applique des `TextEdit` LSP à un texte (fichier non ouvert).
pub fn apply_text_edits(text: &str, edits: &[TextEdit]) -> String {
    // Débuts de lignes (octets).
    let mut starts = vec![0usize];
    for (i, b) in text.bytes().enumerate() {
        if b == b'\n' {
            starts.push(i + 1);
        }
    }
    let offset = |line: usize, ch: usize| -> usize {
        if line >= starts.len() {
            return text.len();
        }
        let begin = starts[line];
        let end = starts.get(line + 1).map_or(text.len(), |&e| e);
        let content = text[begin..end].trim_end_matches(['\n', '\r']);
        begin + utf16_to_byte(content, ch)
    };
    let mut ranges: Vec<(usize, usize, &str)> = edits.iter().map(|e| (offset(e.start.0, e.start.1), offset(e.end.0, e.end.1), e.text.as_str())).collect();
    ranges.sort_by(|a, b| b.0.cmp(&a.0).then(b.1.cmp(&a.1)));
    let mut out = text.to_string();
    for (a, b, t) in ranges {
        let (a, b) = (a.min(out.len()), b.min(out.len()).max(a.min(out.len())));
        out.replace_range(a..b, t);
    }
    out
}

/// Texte d'un `Hover` (`MarkupContent`, `MarkedString` ou tableau).
pub fn hover_text(v: &Value) -> String {
    fn part(v: &Value) -> String {
        match v {
            Value::String(s) => s.clone(),
            Value::Object(o) => o.get("value").and_then(Value::as_str).unwrap_or_default().to_string(),
            Value::Array(a) => a.iter().map(part).filter(|s| !s.is_empty()).collect::<Vec<_>>().join("\n\n"),
            _ => String::new(),
        }
    }
    let raw = part(v.get("contents").unwrap_or(&Value::Null));
    // Blocs de code Markdown : on garde le code, sans les clôtures.
    raw.lines().filter(|l| !l.trim_start().starts_with("```")).collect::<Vec<_>>().join("\n").trim().to_string()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn utf16_columns() {
        let l = "a😀é b";
        assert_eq!(utf16_to_byte(l, 0), 0);
        assert_eq!(utf16_to_byte(l, 1), 1);
        assert_eq!(utf16_to_byte(l, 3), 5); // après l'émoji (2 unités)
        assert_eq!(utf16_to_byte(l, 4), 7);
        assert_eq!(utf16_to_byte(l, 99), l.len());
        assert_eq!(byte_to_utf16(l, 5), 3);
        assert_eq!(byte_to_utf16(l, l.len()), 6);
    }

    #[test]
    fn completion_list_and_edits() {
        let v = json!({"isIncomplete": false, "items": [
            {"label": "color", "kind": 10, "sortText": "b", "textEdit": {"range": {"start": {"line": 0, "character": 2}, "end": {"line": 0, "character": 4}}, "newText": "color: $1;"}, "insertTextFormat": 2},
            {"label": "align-content", "sortText": "a", "documentation": "x"},
            {"nolabel": true}
        ]});
        let items = parse_completion(&v);
        assert_eq!(items.len(), 2);
        assert_eq!(items[0].label, "align-content");
        assert_eq!(items[0].insert, "align-content");
        assert!(items[1].snippet);
        assert_eq!(items[1].edit.as_ref().unwrap().start, (0, 2));
        assert_eq!(items[1].insert, "color: $1;");
        assert_eq!(parse_completion(&json!([{"label": "x"}])).len(), 1);
    }

    #[test]
    fn snippets_expand_to_plain_text() {
        assert_eq!(expand_snippet("color: $1;"), ("color: ;".into(), 7));
        assert_eq!(expand_snippet("<div class=\"${1:a}\">$0</div>"), ("<div class=\"a\"></div>".into(), 15));
        assert_eq!(expand_snippet("${1|true,false|}"), ("true".into(), 0));
        assert_eq!(expand_snippet("a \\$1 b"), ("a $1 b".into(), 6));
        assert_eq!(expand_snippet("${2:x} ${1:y}"), ("x y".into(), 2));
    }

    #[test]
    fn diagnostics_are_sorted() {
        let v = json!([
            {"range": {"start": {"line": 3, "character": 1}, "end": {"line": 3, "character": 4}}, "message": "b", "severity": 2},
            {"range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 1}}, "message": "a", "source": "json"}
        ]);
        let d = parse_diagnostics(&v);
        assert_eq!(d[0].message, "a");
        assert_eq!(d[0].severity, Severity::Error);
        assert_eq!(d[1].severity, Severity::Warning);
        assert_eq!(d[1].end_character, 4);
    }

    #[test]
    fn fuzzy() {
        assert_eq!(fuzzy_score("col", "color"), Some(0));
        assert_eq!(fuzzy_score("Col", "color"), Some(1));
        assert!(fuzzy_score("bgc", "background-color").is_some());
        assert_eq!(fuzzy_score("xyz", "color"), None);
        assert_eq!(fuzzy_score("gBN", "getBeanName"), Some(3));
        assert_eq!(fuzzy_score("str", "to_string"), Some(3));
        assert_eq!(fuzzy_score("ring", "toString"), Some(6));
        assert!(fuzzy_score("gbn", "getBeanName") < fuzzy_score("gbn", "rgbaNormal"));
        assert!(completion_incomplete(&serde_json::json!({"isIncomplete": true, "items": []})));
    }

    #[test]
    fn uris_and_locations() {
        assert_eq!(uri_to_path("file:///tmp/mon%20projet/A.java").unwrap(), std::path::PathBuf::from("/tmp/mon projet/A.java"));
        assert_eq!(uri_to_path("file:///C:/src/A.java").unwrap(), std::path::PathBuf::from("C:/src/A.java"));
        assert_eq!(path_to_uri(std::path::Path::new("/tmp/mon projet/A.java")), "file:///tmp/mon%20projet/A.java");
        assert_eq!(path_to_uri(std::path::Path::new("C:\\src\\Été.java")), "file:///C:/src/%C3%89t%C3%A9.java");
        assert!(uri_to_path("jdt://contents/rt.jar/java.util/List.class").is_none());
        let one = json!({"uri": "file:///a", "range": {"start": {"line": 3, "character": 4}, "end": {"line": 3, "character": 9}}});
        assert_eq!(parse_locations(&one), vec![Location { uri: "file:///a".into(), line: 3, character: 4 }]);
        let links = json!([{"targetUri": "file:///b", "targetRange": {"start": {"line": 1, "character": 0}},
                            "targetSelectionRange": {"start": {"line": 2, "character": 6}}}]);
        assert_eq!(parse_locations(&links)[0].line, 2);
        assert!(parse_locations(&Value::Null).is_empty());
    }

    #[test]
    fn workspace_edits() {
        let v = json!({"documentChanges": [
            {"textDocument": {"uri": "file:///a.java", "version": 1}, "edits": [{"range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 0}}, "newText": "x"}]},
            {"kind": "rename", "oldUri": "file:///a.java", "newUri": "file:///b.java"}
        ]});
        let ops = parse_workspace_edit(&v);
        assert_eq!(ops.len(), 2);
        assert!(matches!(&ops[1], EditOp::Rename { new_uri, .. } if new_uri == "file:///b.java"));
        let c = parse_workspace_edit(&json!({"changes": {"file:///c": [{"range": {"start": {"line": 1, "character": 0}, "end": {"line": 1, "character": 3}}, "newText": "int"}]}}));
        assert!(matches!(&c[0], EditOp::Text { edits, .. } if edits.len() == 1));
        let text = "package a;\nvar x = 1;\r\nclass B {}\n";
        let edits = vec![
            TextEdit { start: (1, 0), end: (1, 3), text: "int".into() },
            TextEdit { start: (0, 10), end: (0, 10), text: "\n\nimport java.util.List;".into() },
            TextEdit { start: (9, 0), end: (9, 0), text: "// fin\n".into() },
        ];
        assert_eq!(apply_text_edits(text, &edits), "package a;\n\nimport java.util.List;\nint x = 1;\r\nclass B {}\n// fin\n");
        assert_eq!(hover_text(&json!({"contents": [{"language": "java", "value": "int total"}, "Le total."]})), "int total\n\nLe total.");
        assert_eq!(hover_text(&json!({"contents": {"kind": "markdown", "value": "```java\nList<String>\n```"}})), "List<String>");
    }
}
