//! Propositions en ligne des Mods (`contributes.inlineCompletionProviders`).
//!
//! Après une courte pause de frappe, la suite proposée par un Mod s'affiche
//! en gris au curseur (Tab pour accepter, Ctrl+→ un mot, Échap pour
//! l'écarter). L'interface ne connaît ni le Mod ni le modèle : elle appelle
//! la commande du premier fournisseur dont le langage et la clause when
//! conviennent, avec le texte autour du curseur. Une seule demande à la fois.

use std::path::{Path, PathBuf};
use std::rc::Rc;

use serde_json::{json, Value};

use super::Workbench;
use crate::core_ffi::Pos;
use crate::mods;

/// Contexte envoyé autour du curseur.
const PREFIX_LINES: usize = 120;
const PREFIX_BYTES: usize = 6000;
const SUFFIX_LINES: usize = 40;
const SUFFIX_BYTES: usize = 2000;

#[derive(Default)]
pub(super) struct InlineState {
    /// Fournisseurs annoncés par le Core.
    providers: Vec<Value>,
    /// Une demande attend sa réponse.
    busy: bool,
    /// Nouvelle pause de frappe pendant l'attente : redemander ensuite.
    again: Option<PathBuf>,
}

/// Coupe `s` à au plus `max` octets, côté gauche (garde la fin) ou droit.
fn clip(s: &str, max: usize, keep_end: bool) -> &str {
    if s.len() <= max {
        return s;
    }
    if keep_end {
        let mut i = s.len() - max;
        while !s.is_char_boundary(i) {
            i += 1;
        }
        &s[i..]
    } else {
        let mut i = max;
        while !s.is_char_boundary(i) {
            i -= 1;
        }
        &s[..i]
    }
}

/// Préfixe et suffixe autour de `pos`, et la fin de la ligne courante.
pub(super) fn fim_context(text: &str, pos: Pos) -> (String, String, String) {
    let lines: Vec<&str> = text.split('\n').collect();
    let line = lines.get(pos.line).copied().unwrap_or_default();
    let col = pos.column.min(line.len());
    let from = pos.line.saturating_sub(PREFIX_LINES);
    let mut prefix = lines[from..pos.line.min(lines.len())].join("\n");
    if pos.line > from {
        prefix.push('\n');
    }
    prefix.push_str(&line[..col]);
    let mut suffix = line[col..].to_string();
    for l in lines.iter().skip(pos.line + 1).take(SUFFIX_LINES) {
        suffix.push('\n');
        suffix.push_str(l);
    }
    (clip(&prefix, PREFIX_BYTES, true).to_string(), clip(&suffix, SUFFIX_BYTES, false).to_string(), line[col..].to_string())
}

/// Le fournisseur `p` vaut pour `language` (liste vide : tous les langages).
fn serves(p: &Value, language: &str) -> bool {
    p.get("languages").and_then(Value::as_array).is_none_or(|l| l.is_empty() || l.iter().any(|x| x.as_str() == Some(language)))
}

impl Workbench {
    pub(super) fn wire_inline(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.editors.inline_requested.connect(move |p| {
            if let Some(me) = me.upgrade() {
                me.request_inline(p);
            }
        });
    }

    /// `inlineCompletionProviders` : fournisseurs des Mods.
    pub(super) fn on_inline_providers(&self, e: &Value) {
        let providers = e.get("providers").and_then(Value::as_array).cloned().unwrap_or_default();
        self.editors.set_inline_enabled(!providers.is_empty());
        self.inline.borrow_mut().providers = providers;
    }

    /// Commande du fournisseur pour ce document, si un convient maintenant.
    fn inline_provider(&self, path: &Path) -> Option<String> {
        let language = self.language_of(path);
        let ctx = self.context_for(Some(path), Some(false), None);
        let st = self.inline.borrow();
        st.providers
            .iter()
            .find(|p| serves(p, &language) && mods::when(p.get("when").and_then(Value::as_str).unwrap_or_default(), &ctx))
            .and_then(|p| p.get("command").and_then(Value::as_str))
            .map(str::to_string)
    }

    fn request_inline(self: &Rc<Self>, path: &Path) {
        if self.inline.borrow().busy {
            self.inline.borrow_mut().again = Some(path.to_path_buf());
            return;
        }
        let Some(command) = self.inline_provider(path) else { return };
        let Some(ed) = self.editors.editor_for(path) else { return };
        let pos = ed.cursor_pos();
        let version = ed.version();
        let (prefix, suffix, rest) = fim_context(&ed.contents(), pos);
        // Au milieu d'un mot ou d'un code déjà écrit : pas de proposition.
        let rest_trim = rest.trim();
        if !rest_trim.is_empty() && !rest_trim.chars().all(|c| ")]}>;,'\"`".contains(c)) {
            return;
        }
        if prefix.trim().is_empty() {
            return;
        }
        self.inline.borrow_mut().busy = true;
        let args = json!([{
            "path": path.to_string_lossy(),
            "language": self.language_of(path),
            "line": pos.line,
            "column": pos.column,
            "prefix": prefix,
            "suffix": suffix,
            "lineRest": rest,
            "maxTokens": 64,
        }]);
        let me = Rc::downgrade(self);
        let path = path.to_path_buf();
        self.run_mod_command(&command, args, move |w, r| {
            w.inline.borrow_mut().busy = false;
            if let Ok(v) = &r {
                let text = v.get("text").and_then(Value::as_str).unwrap_or_default();
                if let Some(ed) = w.editors.editor_for(&path) {
                    if ed.version() == version && ed.cursor_pos() == pos {
                        ed.set_ghost(pos, text);
                    }
                }
            }
            let again = w.inline.borrow_mut().again.take();
            if let (Some(p), Some(me)) = (again, me.upgrade()) {
                me.request_inline(&p);
            }
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fim_context_splits_around_the_cursor() {
        let text = "a\nfn f(x\nb\n";
        let (prefix, suffix, rest) = fim_context(text, Pos::new(1, 6));
        assert_eq!(prefix, "a\nfn f(x");
        assert_eq!(rest, "");
        assert_eq!(suffix, "\nb\n");
        let (p, s, r) = fim_context("foo()", Pos::new(0, 4));
        assert_eq!((p.as_str(), s.as_str(), r.as_str()), ("foo(", ")", ")"));
    }

    #[test]
    fn providers_match_their_languages() {
        assert!(serves(&json!({"command": "x"}), "java"));
        assert!(serves(&json!({"languages": []}), "java"));
        assert!(serves(&json!({"languages": ["java"]}), "java"));
        assert!(!serves(&json!({"languages": ["python"]}), "java"));
    }

    #[test]
    fn clip_keeps_char_boundaries() {
        assert_eq!(clip("ééé", 3, true), "é");
        assert_eq!(clip("ééé", 3, false), "é");
        assert_eq!(clip("abc", 10, true), "abc");
    }
}
