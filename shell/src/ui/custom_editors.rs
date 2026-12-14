//! Éditeurs spécialisés des Mods (Mod API 1.5, `contributes.customEditors`).
//!
//! Un fichier dont le nom correspond aux `filePatterns` d'un éditeur
//! (priorité `default`) s'ouvre dans cet éditeur : l'éditeur de graphes
//! générique (`graph`) ou une vue `.nuiv` (`view`). Le Mod garde le modèle
//! et le sens du document ; l'interface dessine, transmet les gestes, et
//! écrit le texte que le Mod lui donne à l'enregistrement.

use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::prelude::*;
use serde_json::{json, Value};

use super::editors::CustomDoc;
use super::graph_editor::GraphEditor;
use super::mod_views::{ModView, ViewAction};
use super::Workbench;

/// Éditeur ouvert par une session.
#[derive(Clone)]
pub(super) enum SessionView {
    Graph(Rc<GraphEditor>),
    View(Rc<ViewEditor>),
}

pub(super) struct Session {
    pub id: String,
    pub path: PathBuf,
    pub view: SessionView,
}

impl Workbench {
    /// `customEditors` : éditeurs déclarés et vérifiés par le Core.
    pub(super) fn on_custom_editors(&self, e: &Value) {
        *self.custom_editors.borrow_mut() = e.get("editors").and_then(Value::as_array).cloned().unwrap_or_default();
        // Fichiers ouverts en texte avant que l'éditeur soit connu (ligne de
        // commande, session précédente) : rouverts dans l'éditeur spécialisé.
        let Some(me) = self.self_weak().upgrade() else { return };
        for (path, _) in self.editors.open_documents() {
            if let Some(ed) = self.custom_editor_for(&path) {
                if self.editors.close_text_if_unmodified(&path) && !me.open_custom_editor(&path, &ed) {
                    self.editors.open(&path);
                }
            }
        }
    }

    /// Éditeur spécialisé par défaut pour ce fichier.
    pub(super) fn custom_editor_for(&self, path: &Path) -> Option<Value> {
        let name = path.file_name()?.to_string_lossy().to_lowercase();
        let full = path.to_string_lossy().replace('\\', "/").to_lowercase();
        self.custom_editors
            .borrow()
            .iter()
            .find(|ed| {
                ed.get("priority").and_then(Value::as_str) != Some("option")
                    && ed["filePatterns"].as_array().into_iter().flatten().filter_map(Value::as_str).any(|p| {
                        let p = p.to_lowercase();
                        glob(&p, &name) || glob(&p, &full)
                    })
            })
            .cloned()
    }

    /// Ouvre `path` dans l'éditeur spécialisé `ed` ; false si impossible
    /// (le fichier s'ouvre alors en texte).
    pub(super) fn open_custom_editor(self: &Rc<Self>, path: &Path, ed: &Value) -> bool {
        if self.editors.show_if_open(path) {
            return true;
        }
        let n = self.next_request.get();
        let session = format!("ed{n}");
        let kind = ed.get("kind").and_then(Value::as_str).unwrap_or("graph");
        let view = match kind {
            "graph" => {
                let g = GraphEditor::new();
                self.wire_graph(&g, &session, path);
                SessionView::Graph(g)
            }
            "view" => {
                let markup = ed.get("markupPath").and_then(Value::as_str).map(PathBuf::from);
                let Some(markup) = markup else { return false };
                match ViewEditor::new(&session, &markup, ed.get("mod").and_then(Value::as_str).unwrap_or_default()) {
                    Ok(v) => {
                        self.wire_view(&v, &session, path);
                        SessionView::View(v)
                    }
                    Err(e) => {
                        self.panel.log(&format!("Éditeur {} illisible : {e}", ed["id"]));
                        return false;
                    }
                }
            }
            _ => return false,
        };
        let doc: Rc<dyn CustomDoc> = match &view {
            SessionView::Graph(g) => g.clone(),
            SessionView::View(v) => v.clone(),
        };
        self.sessions.borrow_mut().push(Session { id: session.clone(), path: path.to_path_buf(), view: view.clone() });
        self.editors.open_custom(path, doc, StandardIcon::Dashboard);
        let p = path.to_path_buf();
        let sid = session.clone();
        self.request_mod(json!({"type": "editorOpen", "editor": ed["id"], "session": session, "path": path.to_string_lossy()}), move |wb, r| match r {
            Ok(v) => wb.apply_to_session(&sid, &v),
            Err(e) => {
                wb.show_error(&format!("Impossible d'ouvrir {}", p.display()), &e);
                wb.editors.path_deleted(&p);
            }
        });
        true
    }

    fn wire_graph(self: &Rc<Self>, g: &Rc<GraphEditor>, session: &str, path: &Path) {
        let editors = Rc::downgrade(&self.editors);
        let p = path.to_path_buf();
        g.modified_changed.connect(move |_| {
            if let Some(ed) = editors.upgrade() {
                ed.custom_changed(&p);
            }
        });
        let me = Rc::downgrade(self);
        let sid = session.to_string();
        g.edit.connect(move |edit| {
            if let Some(me) = me.upgrade() {
                me.send_edit(&sid, edit.clone());
            }
        });
        self.wire_save(&g.save_requested, session, path);
        let me = Rc::downgrade(self);
        g.open_file.connect(move |f| {
            if let Some(me) = me.upgrade() {
                let path = PathBuf::from(f);
                let path = if path.is_absolute() { path } else { me.sidebar.root().join(path) };
                if path.is_file() {
                    me.open(&path);
                }
            }
        });
    }

    fn wire_view(self: &Rc<Self>, v: &Rc<ViewEditor>, session: &str, path: &Path) {
        let me = Rc::downgrade(self);
        let sid = session.to_string();
        v.view.action.connect(move |a: &ViewAction| {
            if let Some(me) = me.upgrade() {
                me.send_edit(&sid, json!({"kind": "action", "action": a.action, "value": a.value}));
            }
        });
        self.wire_save(&v.save_requested, session, path);
    }

    /// Ctrl+S : le Mod donne le texte, l'interface l'écrit.
    fn wire_save(self: &Rc<Self>, signal: &Signal<()>, session: &str, path: &Path) {
        let me = Rc::downgrade(self);
        let sid = session.to_string();
        let p = path.to_path_buf();
        signal.connect(move |_| {
            let Some(me) = me.upgrade() else { return };
            let (sid2, p2) = (sid.clone(), p.clone());
            me.request_mod(json!({"type": "editorSave", "session": sid, "path": p.to_string_lossy()}), move |wb, r| {
                let written = r.and_then(|v| match v.get("text").and_then(Value::as_str) {
                    Some(t) => crate::workspace::write_text(&p2, t).map_err(|e| e.to_string()),
                    None => Err("le Mod n'a pas donné de texte".into()),
                });
                match written {
                    Ok(()) => wb.panel.log(&format!("{} enregistré", p2.display())),
                    Err(e) => {
                        wb.set_session_modified(&sid2);
                        wb.show_error(&format!("Échec de l'enregistrement de {}", p2.display()), &e);
                    }
                }
            });
        });
    }

    fn set_session_modified(&self, session: &str) {
        if let Some(s) = self.sessions.borrow().iter().find(|s| s.id == session) {
            match &s.view {
                SessionView::Graph(g) => g.set_modified(true),
                SessionView::View(v) => v.set_modified(true),
            }
        }
    }

    fn send_edit(&self, session: &str, edit: Value) {
        let sid = session.to_string();
        self.request_mod(json!({"type": "editorEdit", "session": session, "edit": edit}), move |wb, r| match r {
            Ok(v) => wb.apply_to_session(&sid, &v),
            Err(e) => wb.status.set_message(&e),
        });
    }

    /// Réponse du Mod ou `editorUpdate` : nouveau document, état, message.
    fn apply_to_session(&self, session: &str, v: &Value) {
        let view = self.sessions.borrow().iter().find(|s| s.id == session).map(|s| s.view.clone());
        match view {
            Some(SessionView::Graph(g)) => g.apply_response(v),
            Some(SessionView::View(e)) => e.apply_response(v),
            None => {}
        }
    }

    /// `editorUpdate` venu du Mod.
    pub(super) fn on_editor_update(&self, e: &Value) {
        let session = e.get("session").and_then(Value::as_str).unwrap_or_default().to_string();
        if e.get("closed").and_then(Value::as_bool) == Some(true) {
            let path = self.sessions.borrow().iter().find(|s| s.id == session).map(|s| s.path.clone());
            if let Some(p) = path {
                let why = e.get("error").and_then(Value::as_str).unwrap_or("le Mod a fermé l'éditeur");
                self.status.set_message(&format!("{} : {why}", p.display()));
                self.editors.path_deleted(&p);
            }
            return;
        }
        self.apply_to_session(&session, e);
    }

    /// Onglet fermé : fin de la session.
    pub(super) fn on_document_closed(&self, path: &Path) {
        let gone: Vec<String> = {
            let mut sessions = self.sessions.borrow_mut();
            let ids = sessions.iter().filter(|s| s.path == path).map(|s| s.id.clone()).collect();
            sessions.retain(|s| s.path != path);
            ids
        };
        for id in gone {
            self.post_to_mods(json!({"type": "editorClose", "session": id}));
        }
    }

    /// Message à l'hôte des Mods dont `done` reçoit la réponse.
    pub(super) fn request_mod(&self, mut message: Value, done: impl Fn(&Workbench, Result<Value, String>) + 'static) {
        let id = self.next_request.get();
        self.next_request.set(id + 1);
        self.pending.borrow_mut().insert(id, Box::new(done));
        message["requestId"] = json!(id);
        self.post_to_mods(message);
    }
}

/// Éditeur spécialisé en vue `.nuiv` : actions envoyées au Mod, propriétés
/// reçues (`values`).
pub(super) struct ViewEditor {
    root: VBoxLayout,
    view: Rc<ModView>,
    modified: std::cell::Cell<bool>,
    pub modified_changed: Signal<()>,
    pub save_requested: Signal<()>,
}

impl ViewEditor {
    fn new(session: &str, markup: &Path, mod_id: &str) -> Result<Rc<Self>, String> {
        let view = ModView::new(session);
        view.load_markup(markup, None, mod_id)?;
        let root = VBoxLayout::with_spacing(0);
        root.set_hexpand(true);
        root.set_vexpand(true);
        root.add_widget(&view.root);
        Ok(Rc::new(Self { root, view, modified: std::cell::Cell::new(false), modified_changed: Signal::new(), save_requested: Signal::new() }))
    }

    fn apply_response(&self, r: &Value) {
        if let Some(values) = r.get("values") {
            self.view.set_values(values);
        }
        if let Some(m) = r.get("modified").and_then(Value::as_bool) {
            self.set_modified(m);
        }
    }

    fn set_modified(&self, m: bool) {
        if self.modified.replace(m) != m {
            self.modified_changed.emit(&());
        }
    }
}

impl CustomDoc for ViewEditor {
    fn widget(&self) -> &VBoxLayout {
        &self.root
    }

    fn is_modified(&self) -> bool {
        self.modified.get()
    }

    fn save(&self, _: &Path) -> Result<(), String> {
        self.save_requested.emit(&());
        self.set_modified(false);
        Ok(())
    }
}

/// Motif glob : `*` (tout, `/` compris) et `?`.
pub(super) fn glob(pattern: &str, text: &str) -> bool {
    let (p, t): (Vec<char>, Vec<char>) = (pattern.chars().collect(), text.chars().collect());
    let (mut pi, mut ti, mut star, mut mark) = (0, 0, None, 0);
    while ti < t.len() {
        if pi < p.len() && (p[pi] == '?' || p[pi] == t[ti]) {
            pi += 1;
            ti += 1;
        } else if pi < p.len() && p[pi] == '*' {
            star = Some(pi);
            mark = ti;
            pi += 1;
        } else if let Some(s) = star {
            pi = s + 1;
            mark += 1;
            ti = mark;
        } else {
            return false;
        }
    }
    while pi < p.len() && p[pi] == '*' {
        pi += 1;
    }
    pi == p.len()
}

#[cfg(test)]
mod tests {
    use super::glob;

    #[test]
    fn file_patterns_match_names_and_paths() {
        assert!(glob("*.uml.json", "classes.uml.json"));
        assert!(!glob("*.uml.json", "classes.json"));
        assert!(glob("*/diagrams/*.json", "/home/a/diagrams/x.json"));
        assert!(glob("docker-compose.y?ml", "docker-compose.yaml"));
        assert!(!glob("docker-compose.y?ml", "docker-compose.yml"));
    }
}
