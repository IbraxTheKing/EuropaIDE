//! Documents et fichiers partagés avec les Mods (Mod API 1.3) :
//! participants à l'enregistrement, opérations de l'explorateur,
//! fichiers écrits par les Mods.

use std::path::{Path, PathBuf};
use std::rc::Rc;

use serde_json::{json, Value};

use super::Workbench;

impl Workbench {
    pub(super) fn wire_documents(self: &Rc<Self>) {
        let w = Rc::downgrade(self);
        *self.editors.before_save.borrow_mut() = Some(Rc::new(move |p: &Path| w.upgrade().is_some_and(|me| me.will_save(p))));
        let me = Rc::downgrade(self);
        self.sidebar.file_created.connect(move |p| {
            if let Some(me) = me.upgrade() {
                me.files_created(std::slice::from_ref(p));
            }
        });
    }

    /// `documentTypes` : types connus et participants à l'enregistrement.
    pub(super) fn on_document_types(&self, e: &Value) {
        *self.save_participants.borrow_mut() = e.get("saveParticipants").and_then(Value::as_array).cloned().unwrap_or_default();
        *self.rename_patterns.borrow_mut() = e
            .get("renameParticipants")
            .and_then(Value::as_array)
            .into_iter()
            .flatten()
            .flat_map(|p| p.get("filePatterns").and_then(Value::as_array).cloned().unwrap_or_default())
            .filter_map(|v| v.as_str().map(str::to_string))
            .collect();
    }

    /// Un Mod participe-t-il à l'enregistrement de ce document ? Les motifs
    /// sont vérifiés par le Core : un participant à motifs est toujours
    /// interrogé.
    fn has_save_participant(&self, language: &str) -> bool {
        self.save_participants.borrow().iter().any(|p| {
            let list = |k: &str| p.get(k).and_then(Value::as_array).cloned().unwrap_or_default();
            let (langs, patterns) = (list("languages"), list("patterns"));
            (langs.is_empty() && patterns.is_empty()) || !patterns.is_empty() || langs.iter().any(|l| l == language || l == "*")
        })
    }

    /// Avant l'enregistrement : demande aux Mods leurs modifications, les
    /// applique, puis enregistre. false : pas de participant, enregistrement
    /// immédiat.
    fn will_save(&self, path: &Path) -> bool {
        let language = self.language_of(path);
        if self.mod_host.borrow().is_none() || !self.has_save_participant(&language) {
            return false;
        }
        if !self.saving.borrow_mut().insert(path.to_path_buf()) {
            return true; // déjà en cours
        }
        // Le Core doit avoir le texte courant.
        self.flush_changes();
        let id = self.next_request.get();
        self.next_request.set(id + 1);
        let p = path.to_path_buf();
        self.pending.borrow_mut().insert(
            id,
            Box::new(move |wb: &Workbench, r: Result<Value, String>| {
                if let Ok(v) = &r {
                    let edit = v.get("edit").cloned().unwrap_or(Value::Null);
                    let has_edits = edit.get("changes").and_then(Value::as_object).is_some_and(|c| c.values().any(|e| e.as_array().is_some_and(|a| !a.is_empty())));
                    if has_edits {
                        wb.apply_workspace_edit(&edit);
                        let by: Vec<String> = v.get("participants").and_then(Value::as_array).into_iter().flatten().filter_map(Value::as_str).map(str::to_string).collect();
                        wb.panel.log(&format!("Avant l'enregistrement de {} : modifications de {}", p.display(), by.join(", ")));
                    }
                }
                wb.saving.borrow_mut().remove(&p);
                wb.editors.save_path_now(&p);
            }),
        );
        self.post_to_mods(json!({"type": "willSave", "path": path.to_string_lossy(), "language": language, "reason": "manual", "requestId": id}));
        true
    }

    /// Opérations de l'explorateur, pour les Mods et le bus d'évènements.
    pub(super) fn files_created(&self, paths: &[PathBuf]) {
        let files: Vec<String> = paths.iter().map(|p| p.to_string_lossy().into_owned()).collect();
        self.post_to_mods(json!({"type": "didCreateFiles", "files": files}));
    }

    pub(super) fn files_deleted(&self, paths: &[PathBuf]) {
        let files: Vec<String> = paths.iter().map(|p| p.to_string_lossy().into_owned()).collect();
        self.post_to_mods(json!({"type": "didDeleteFiles", "files": files}));
    }

    pub(super) fn file_renamed(&self, from: &Path, to: &Path) {
        self.post_to_mods(json!({"type": "didRenameFiles", "files": [{"from": from.to_string_lossy(), "to": to.to_string_lossy()}]}));
    }

    /// `filesChanged` : fichiers écrits par un Mod (fs/*) : l'explorateur suit.
    pub(super) fn on_files_changed(&self, e: &Value) {
        if e.get("source").and_then(Value::as_str) == Some("ui") {
            return;
        }
        self.sidebar.refresh_tree();
    }
}
