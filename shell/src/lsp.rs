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
    }
}
