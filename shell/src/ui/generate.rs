//! Aides à l'écriture inspirées d'IntelliJ : documentation au survol
//! (avec les erreurs sous le pointeur), menu « Générer » (Ctrl+Espace :
//! constructeur, getters, setters, toString, equals/hashCode, avec la liste
//! des champs à cocher) et aller au test d'une classe ou le créer
//! (Ctrl+Maj+T). La génération est faite par le Mod du langage (commandes
//! `java.classInfo`, `java.generate`, `java.createTest`).

use std::path::{Path, PathBuf};
use std::rc::Rc;

use serde_json::{json, Value};

use super::Workbench;
use crate::core_ffi::Pos;
use crate::lsp;

/// Étape du menu « Générer » en attente d'un choix.
pub enum GenPick {
    /// Genres proposés (`kinds` de `java.classInfo`).
    Kinds { path: PathBuf, line: usize, kinds: Vec<Value> },
    /// Champs à cocher pour un genre.
    Fields { path: PathBuf, line: usize, kind: String, names: Vec<String> },
}

fn is_jvm_source(path: &Path) -> bool {
    matches!(path.extension().and_then(|e| e.to_str()), Some("java" | "kt"))
}

impl Workbench {
    pub(super) fn wire_generate(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.editors.hover_requested.connect(move |(p, pos)| {
            if let Some(me) = me.upgrade() {
                me.hover_at(p, *pos);
            }
        });
        let me = Rc::downgrade(self);
        self.editors.generate_requested.connect(move |p| {
            if let Some(me) = me.upgrade() {
                me.generate_menu(p);
            }
        });
        let me = Rc::downgrade(self);
        self.editors.choices_checked.connect(move |(p, picked)| {
            if let Some(me) = me.upgrade() {
                me.on_checked(p, picked);
            }
        });
    }

    // ── Survol ──

    /// Erreurs sous le pointeur puis documentation du serveur de langage.
    fn hover_at(&self, path: &Path, pos: Pos) {
        let Some(e) = self.editors.editor_for(path) else { return };
        let line = e.line_text(pos.line).unwrap_or_default();
        let ch = lsp::byte_to_utf16(&line, pos.column) as u64;
        let at = |d: &Value, p: &str| (d.pointer(&format!("{p}/line")).and_then(Value::as_u64).unwrap_or(0), d.pointer(&format!("{p}/character")).and_then(Value::as_u64).unwrap_or(0));
        let here = (pos.line as u64, ch);
        let problems: Vec<String> = self
            .raw_diagnostics_at(path, pos.line, pos.line)
            .iter()
            .filter(|d| at(d, "/range/start") <= here && here <= at(d, "/range/end"))
            .filter_map(|d| d.get("message").and_then(Value::as_str).map(|m| format!("⚠ {}", m.lines().next().unwrap_or_default())))
            .collect();
        let params = json!({"position": lsp::from_pos(pos, &line)});
        let p = path.to_path_buf();
        self.lsp_request(path, "textDocument/hover", params, move |wb, r| {
            let doc = r.ok().map(|v| lsp::hover_text(&v)).unwrap_or_default();
            let mut text = problems.join("\n");
            if !doc.trim().is_empty() {
                if !text.is_empty() {
                    text.push_str("\n\n");
                }
                text.push_str(doc.trim());
            }
            if let (false, Some(e)) = (text.is_empty(), wb.editors.editor_for(&p)) {
                e.show_hover(pos, &text);
            }
        });
    }

    // ── Générer ──

    /// Ctrl+Espace : genres de membres que l'on peut générer dans la classe
    /// sous le curseur.
    pub fn generate_menu(&self, path: &Path) {
        let Some(e) = self.editors.editor_for(path) else { return };
        if !is_jvm_source(path) {
            return self.status.set_message("Générer : disponible dans les fichiers Java et Kotlin.");
        }
        let line = e.cursor_pos().line;
        let p = path.to_path_buf();
        let args = json!([{"path": path.to_string_lossy(), "text": e.contents(), "line": line}]);
        self.run_mod_command("java.classInfo", args, move |wb, r| {
            let info = match r {
                Ok(v) if v.is_object() => v,
                Ok(_) => return wb.status.set_message("Placez le curseur dans une classe pour générer du code."),
                Err(err) => return wb.show_error("Générer impossible", &err),
            };
            let kinds = info.get("kinds").and_then(Value::as_array).cloned().unwrap_or_default();
            let Some(e) = wb.editors.editor_for(&p) else { return };
            let name = info.get("name").and_then(Value::as_str).unwrap_or_default().to_string();
            let labels = kinds
                .iter()
                .map(|k| (k.get("label").and_then(Value::as_str).unwrap_or_default().to_string(), name.clone()))
                .collect();
            wb.nav.borrow_mut().run_menu = None;
            wb.nav.borrow_mut().generate = Some(GenPick::Kinds { path: p.clone(), line, kinds });
            e.show_choices(labels);
        });
    }

    /// Choix dans une liste du menu « Générer » ; `false` si la liste
    /// ouverte n'en vient pas.
    pub(super) fn on_generate_choice(&self, path: &Path, i: usize) -> bool {
        let pick = self.nav.borrow_mut().generate.take();
        let Some(GenPick::Kinds { path: p, line, kinds }) = pick else {
            self.nav.borrow_mut().generate = pick;
            return false;
        };
        if p != path {
            return true;
        }
        let Some(kind) = kinds.get(i) else { return true };
        let id = kind.get("id").and_then(Value::as_str).unwrap_or_default().to_string();
        if id == "test" {
            self.go_to_test();
            return true;
        }
        let fields = kind.get("fields").and_then(Value::as_array).cloned().unwrap_or_default();
        if fields.is_empty() {
            self.run_generate(path, line, &id, Vec::new());
            return true;
        }
        let Some(e) = self.editors.editor_for(path) else { return true };
        let s = |f: &Value, k: &str| f.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
        let names = fields.iter().map(|f| s(f, "name")).collect();
        let labels = fields.iter().map(|f| (s(f, "label"), "Espace : cocher".to_string())).collect();
        let checked = fields.iter().map(|f| f.get("checked").and_then(Value::as_bool).unwrap_or(true)).collect();
        self.nav.borrow_mut().generate = Some(GenPick::Fields { path: path.to_path_buf(), line, kind: id, names });
        e.show_checklist(labels, checked);
        true
    }

    fn on_checked(&self, path: &Path, picked: &[usize]) {
        let Some(GenPick::Fields { path: p, line, kind, names }) = self.nav.borrow_mut().generate.take() else { return };
        if p != path {
            return;
        }
        let fields = picked.iter().filter_map(|&i| names.get(i).cloned()).collect();
        self.run_generate(path, line, &kind, fields);
    }

    fn run_generate(&self, path: &Path, line: usize, kind: &str, fields: Vec<String>) {
        let Some(e) = self.editors.editor_for(path) else { return };
        let p = path.to_path_buf();
        let args = json!([{"path": path.to_string_lossy(), "text": e.contents(), "line": line, "kind": kind, "fields": fields}]);
        self.run_mod_command("java.generate", args, move |wb, r| {
            let v = match r {
                Ok(v) => v,
                Err(err) => return wb.show_error("Générer impossible", &err),
            };
            if let Some(err) = v.get("error").and_then(Value::as_str).filter(|s| !s.is_empty()) {
                return wb.status.set_message(err);
            }
            let Some(e) = wb.editors.editor_for(&p) else { return };
            let n = |x: &Value, k: &str| x.get(k).and_then(Value::as_u64).unwrap_or(0) as usize;
            let edits: Vec<(Pos, Pos, String)> = v
                .get("edits")
                .and_then(Value::as_array)
                .map(|a| {
                    a.iter()
                        .map(|x| {
                            let start = Pos::new(n(x, "line"), n(x, "column"));
                            let end = Pos::new(start.line, start.column + n(x, "remove"));
                            (start, end, x.get("text").and_then(Value::as_str).unwrap_or_default().to_string())
                        })
                        .collect()
                })
                .unwrap_or_default();
            e.apply_edits(edits);
            if let Some(l) = v.get("cursorLine").and_then(Value::as_i64).filter(|l| *l >= 0) {
                let l = l as usize;
                let col = e.line_text(l).map_or(0, |t| t.len() - t.trim_start().len());
                e.goto(Pos::new(l, col));
            }
            e.focus();
            wb.status.set_message("Code généré.");
        });
    }

    // ── Tests ──

    /// Ctrl+Maj+T : ouvre le test de la classe courante (créé avec JUnit 5
    /// s'il n'existe pas), ou la classe testée depuis un test.
    pub fn go_to_test(&self) {
        let Some(path) = self.editors.current_path() else { return };
        if !is_jvm_source(&path) {
            return self.status.set_message("Tests : disponible dans les fichiers Java et Kotlin.");
        }
        let text = self.editors.editor_for(&path).map(|e| e.contents()).unwrap_or_default();
        self.run_mod_command("java.createTest", json!([{"path": path.to_string_lossy(), "text": text}]), |wb, r| match r {
            Err(err) => wb.show_error("Test impossible", &err),
            Ok(v) => {
                if v.get("created").and_then(Value::as_bool).unwrap_or(false) {
                    wb.sidebar.refresh_tree();
                    wb.status.set_message("Classe de test créée (JUnit 5).");
                }
            }
        });
    }
}
