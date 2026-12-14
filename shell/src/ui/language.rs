//! Langages dans l'interface : coloration (grammaires des Mods), documents
//! synchronisés avec les serveurs de langage, diagnostics (« Problèmes » et
//! soulignés), complétion et formatage.

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};
use std::rc::Rc;

use serde_json::{json, Value};

use super::code_editor::{CodeEditor, Mark};
use super::panel::Problem;
use super::Workbench;
use crate::core_ffi::Pos;
use crate::highlight::Languages;
use crate::lsp::{self, Diagnostic};
use crate::workspace;

/// Pause de frappe avant d'envoyer le texte aux serveurs de langage.
pub const SYNC_DELAY_MS: u64 = 300;

#[derive(Default)]
pub struct LanguageState {
    pub languages: Languages,
    /// Serveurs de langage connus (évènement `languageServers`).
    servers: Vec<Value>,
    /// Diagnostics par fichier (clé normalisée) puis par serveur.
    diagnostics: BTreeMap<String, (PathBuf, BTreeMap<String, Vec<Diagnostic>>)>,
    /// Diagnostics bruts (JSON LSP) par fichier puis par serveur, renvoyés
    /// aux serveurs avec `textDocument/codeAction`.
    raw_diagnostics: BTreeMap<String, BTreeMap<String, Vec<Value>>>,
    /// Documents modifiés pas encore envoyés.
    dirty: BTreeSet<PathBuf>,
}

/// Clé de comparaison des chemins (les URI LSP peuvent changer la casse de la
/// lettre de lecteur sous Windows).
pub(super) fn path_key(p: &Path) -> String {
    let s = p.to_string_lossy().replace('\\', "/");
    if cfg!(windows) { s.to_lowercase() } else { s }
}

/// Position LSP (ligne, caractère UTF-16) → position de l'éditeur.
pub(super) fn lsp_pos(e: &CodeEditor, line: usize, character: usize) -> Pos {
    match e.line_text(line) {
        Some(t) => Pos::new(line, lsp::utf16_to_byte(&t, character)),
        None => {
            let last = e.line_count().saturating_sub(1);
            Pos::new(last, e.line_text(last).map_or(0, |t| t.len()))
        }
    }
}

impl Workbench {
    pub(super) fn wire_language(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.editors.opened.connect(move |p| {
            if let Some(me) = me.upgrade() {
                me.on_document_opened(p);
            }
        });
        let me = Rc::downgrade(self);
        self.editors.text_changed.connect(move |p| {
            if let Some(me) = me.upgrade() {
                me.lang.borrow_mut().dirty.insert(p.clone());
                me.sync_timer.start();
            }
        });
        let me = Rc::downgrade(self);
        self.sync_timer.timeout().connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.flush_changes();
            }
        });
        let me = Rc::downgrade(self);
        self.editors.saved.connect(move |p| {
            if let Some(me) = me.upgrade() {
                me.flush_changes();
                me.post_to_mods(json!({"type": "didSave", "path": p.to_string_lossy()}));
            }
        });
        let me = Rc::downgrade(self);
        self.editors.closed.connect(move |p| {
            if let Some(me) = me.upgrade() {
                me.on_document_closed(p);
                me.on_view_tab_closed(p);
                me.lang.borrow_mut().dirty.remove(p);
                // Les diagnostics restent : les serveurs de projet (JDT LS)
                // les publient aussi pour les fichiers fermés, et les autres
                // les effacent eux-mêmes à la fermeture.
                me.post_to_mods(json!({"type": "didClose", "path": p.to_string_lossy()}));
            }
        });
        let me = Rc::downgrade(self);
        self.editors.completion_requested.connect(move |(p, trigger)| {
            if let Some(me) = me.upgrade() {
                me.request_completion(p, *trigger);
            }
        });
        let me = Rc::downgrade(self);
        self.panel.problem_activated.connect(move |(p, line, character)| {
            if let Some(me) = me.upgrade() {
                me.open(p);
                if let Some(e) = me.editors.editor_for(p) {
                    e.goto(lsp_pos(&e, *line, *character));
                }
            }
        });
    }

    /// Langage d'un fichier : celui d'un Mod s'il le déclare, sinon le nôtre.
    pub(super) fn language_of(&self, path: &Path) -> String {
        match self.lang.borrow().languages.for_path(path) {
            Some(l) => l.id.clone(),
            None => workspace::language_id(path).to_string(),
        }
    }

    fn on_document_opened(&self, path: &Path) {
        let Some(editor) = self.editors.editor_for(path) else { return };
        self.apply_language(path, &editor);
        self.post_to_mods(json!({
            "type": "didOpen",
            "path": path.to_string_lossy(),
            "language": self.language_of(path),
            "text": editor.contents(),
        }));
        // Diagnostics déjà publiés (pom.xml signalé par JDT LS à l'import…).
        self.refresh_problems();
    }

    /// Grammaire et caractères de complétion d'un éditeur.
    fn apply_language(&self, path: &Path, editor: &CodeEditor) {
        let language = self.language_of(path);
        let (grammar, errors, triggers) = {
            let mut st = self.lang.borrow_mut();
            let g = st.languages.grammar_for(path);
            let errors = std::mem::take(&mut st.languages.errors);
            (g, errors, trigger_chars(&st.servers, &language))
        };
        for e in errors {
            self.panel.log(&e);
        }
        editor.set_grammar(grammar);
        editor.set_trigger_chars(triggers);
    }

    /// La liste des Mods a changé : langages et grammaires.
    pub(super) fn on_languages_changed(&self, mods: &[Value]) {
        self.lang.borrow_mut().languages.set_from_mods(mods);
        for (p, e) in self.editors.open_documents() {
            self.apply_language(&p, &e);
        }
    }

    pub(super) fn on_language_servers(&self, e: &Value) {
        let servers = e.get("servers").and_then(Value::as_array).cloned().unwrap_or_default();
        for s in &servers {
            let id = s.get("id").and_then(Value::as_str).unwrap_or_default();
            if s.get("state").and_then(Value::as_str) == Some("failed") {
                self.panel.log(&format!("Serveur de langage {id} en échec."));
            }
        }
        self.lang.borrow_mut().servers = servers;
        for (p, e) in self.editors.open_documents() {
            let language = self.language_of(&p);
            let t = trigger_chars(&self.lang.borrow().servers, &language);
            e.set_trigger_chars(t);
        }
    }

    /// Envoie le texte des documents modifiés.
    pub(super) fn flush_changes(&self) {
        self.sync_timer.stop();
        let dirty = std::mem::take(&mut self.lang.borrow_mut().dirty);
        for p in dirty {
            if let Some(e) = self.editors.editor_for(&p) {
                self.post_to_mods(json!({"type": "didChange", "path": p.to_string_lossy(), "text": e.contents()}));
            }
        }
    }

    pub(super) fn on_diagnostics(&self, e: &Value) {
        let path = PathBuf::from(e.get("path").and_then(Value::as_str).unwrap_or_default());
        let server = e.get("server").and_then(Value::as_str).unwrap_or_default().to_string();
        let diags = lsp::parse_diagnostics(e.get("diagnostics").unwrap_or(&Value::Null));
        {
            let mut st = self.lang.borrow_mut();
            let raw = e.get("diagnostics").and_then(Value::as_array).cloned().unwrap_or_default();
            let r = st.raw_diagnostics.entry(path_key(&path)).or_default();
            if raw.is_empty() {
                r.remove(&server);
            } else {
                r.insert(server.clone(), raw);
            }
            let entry = st.diagnostics.entry(path_key(&path)).or_insert_with(|| (path.clone(), BTreeMap::new()));
            if diags.is_empty() {
                entry.1.remove(&server);
            } else {
                entry.1.insert(server, diags);
            }
            if entry.1.is_empty() {
                st.diagnostics.remove(&path_key(&path));
            }
        }
        self.refresh_problems();
        // Premier diagnostic du document courant : son serveur est prêt,
        // sa structure peut être demandée.
        if self.editors.current_path().as_deref() == Some(path.as_path()) && self.structure_is_empty() {
            self.schedule_structure();
        }
    }

    /// Met à jour « Problèmes » et les soulignés des éditeurs.
    fn refresh_problems(&self) {
        let st = self.lang.borrow();
        let mut problems = Vec::new();
        for (path, by_server) in st.diagnostics.values() {
            let mut all: Vec<&Diagnostic> = by_server.values().flatten().collect();
            all.sort_by_key(|d| (d.line, d.character));
            problems.extend(all.into_iter().map(|d| Problem {
                path: path.clone(),
                line: d.line,
                character: d.character,
                severity: d.severity,
                message: d.message.clone(),
                source: d.source.clone(),
            }));
        }
        let docs = self.editors.open_documents();
        let marks: Vec<(Rc<CodeEditor>, Vec<Mark>)> = docs
            .into_iter()
            .map(|(p, e)| {
                let marks = st
                    .diagnostics
                    .get(&path_key(&p))
                    .map(|(_, by_server)| {
                        by_server
                            .values()
                            .flatten()
                            .map(|d| Mark {
                                start: lsp_pos(&e, d.line, d.character),
                                end: lsp_pos(&e, d.end_line, d.end_character),
                                severity: d.severity,
                                message: d.message.clone(),
                            })
                            .collect()
                    })
                    .unwrap_or_default();
                (e, marks)
            })
            .collect();
        drop(st);
        self.panel.set_problems(&problems, &self.sidebar.root());
        for (e, m) in marks {
            e.set_marks(m);
        }
        self.show_mark_at_cursor();
    }

    /// Message du diagnostic sous le curseur, dans la barre d'état.
    pub(super) fn show_mark_at_cursor(&self) {
        if let Some(m) = self.editors.current_editor().and_then(|e| e.mark_at_cursor()) {
            self.status.set_message(&format!("{} : {}", m.severity.label(), m.message.lines().next().unwrap_or_default()));
        }
    }

    /// Diagnostics bruts de `path` qui touchent les lignes `from..=to`.
    pub(super) fn raw_diagnostics_at(&self, path: &Path, from: usize, to: usize) -> Vec<Value> {
        let st = self.lang.borrow();
        let Some(by_server) = st.raw_diagnostics.get(&path_key(path)) else { return Vec::new() };
        let line = |d: &Value, p: &str| d.pointer(p).and_then(Value::as_u64).unwrap_or(0) as usize;
        by_server
            .values()
            .flatten()
            .filter(|d| line(d, "/range/start/line") <= to && line(d, "/range/end/line") >= from)
            .cloned()
            .collect()
    }

    /// Envoie une requête au serveur de langage du document `path`.
    pub(super) fn lsp_request(&self, path: &Path, method: &str, params: Value, done: impl Fn(&Workbench, Result<Value, String>) + 'static) {
        self.lsp_request_with(json!({"path": path.to_string_lossy()}), method, params, done);
    }

    /// Requête LSP : `target` choisit le serveur (`path`, `language` ou
    /// `server`, et `"document": false` pour ne pas ajouter le document).
    pub(super) fn lsp_request_with(&self, target: Value, method: &str, params: Value, done: impl Fn(&Workbench, Result<Value, String>) + 'static) {
        self.flush_changes();
        let id = self.next_request.get();
        self.next_request.set(id + 1);
        self.pending.borrow_mut().insert(id, Box::new(done));
        let mut msg = json!({"type": "lsp", "requestId": id, "method": method, "params": params});
        if let (Some(m), Some(t)) = (msg.as_object_mut(), target.as_object()) {
            for (k, v) in t {
                m.insert(k.clone(), v.clone());
            }
        }
        self.post_to_mods(msg);
    }

    fn request_completion(&self, path: &Path, trigger: Option<char>) {
        let Some(editor) = self.editors.editor_for(path) else { return };
        let pos = editor.cursor_pos();
        let line = editor.line_text(pos.line).unwrap_or_default();
        let context = match trigger {
            Some(c) => json!({"triggerKind": 2, "triggerCharacter": c.to_string()}),
            None => json!({"triggerKind": 1}),
        };
        let version = editor.version();
        let ticket = editor.next_completion_ticket();
        let p = path.to_path_buf();
        self.lsp_request(path, "textDocument/completion", json!({"position": lsp::from_pos(pos, &line), "context": context}), move |wb, r| {
            let Ok(v) = r else { return };
            let Some(e) = wb.editors.editor_for(&p) else { return };
            // Une demande plus récente est partie, ou le curseur a changé de
            // ligne : cette réponse est périmée.
            if !e.is_current_completion(ticket) || e.cursor_pos().line != pos.line || e.version() < version {
                return;
            }
            e.show_completion_list(lsp::parse_completion(&v), e.word_start(), lsp::completion_incomplete(&v));
        });
    }

    /// Formate le document courant (Maj+Alt+F).
    pub fn format_document(&self) {
        let (Some(path), Some(editor)) = (self.editors.current_path(), self.editors.current_editor()) else { return };
        let version = editor.version();
        let p = path.clone();
        self.lsp_request(&path, "textDocument/formatting", json!({"options": {"tabSize": 4, "insertSpaces": true}}), move |wb, r| {
            let Some(e) = wb.editors.editor_for(&p) else { return };
            match r {
                Err(err) => wb.status.set_message(&format!("Formatage impossible : {err}")),
                Ok(v) if e.version() == version => {
                    let edits = lsp::parse_text_edits(&v)
                        .into_iter()
                        .map(|t| (lsp_pos(&e, t.start.0, t.start.1), lsp_pos(&e, t.end.0, t.end.1), t.text))
                        .collect();
                    e.apply_edits(edits);
                }
                Ok(_) => wb.status.set_message("Le document a changé pendant le formatage : réessayez."),
            }
        });
    }
}

/// Caractères déclencheurs de complétion des serveurs d'un langage.
fn trigger_chars(servers: &[Value], language: &str) -> Vec<char> {
    let mut out = Vec::new();
    for s in servers {
        let serves = s.get("languages").and_then(Value::as_array).is_some_and(|l| l.iter().any(|x| x.as_str() == Some(language)));
        if !serves {
            continue;
        }
        for c in s.pointer("/capabilities/completionProvider/triggerCharacters").and_then(Value::as_array).into_iter().flatten() {
            if let Some(ch) = c.as_str().and_then(|t| t.chars().next()) {
                if !out.contains(&ch) {
                    out.push(ch);
                }
            }
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn triggers_from_capabilities() {
        let servers = vec![
            json!({"id": "css", "languages": ["css", "scss"], "capabilities": {"completionProvider": {"triggerCharacters": ["/", "-", ":"]}}}),
            json!({"id": "json", "languages": ["json"], "capabilities": {"completionProvider": {"triggerCharacters": ["\"", ":"]}}}),
            json!({"id": "html", "languages": ["html"]}),
        ];
        assert_eq!(trigger_chars(&servers, "scss"), vec!['/', '-', ':']);
        assert_eq!(trigger_chars(&servers, "json"), vec!['"', ':']);
        assert!(trigger_chars(&servers, "html").is_empty());
    }
}
