//! Glisser-déposer :
//! - dans l'explorateur, un fichier ou un dossier glissé sur un dossier y est
//!   déplacé (avec la refactorisation Java, comme « Déplacer vers… ») ;
//! - des fichiers de l'Explorateur, du Finder ou de Fichiers déposés sur un
//!   dossier de l'arborescence y sont copiés ;
//! - déposés sur la fenêtre : un fichier s'ouvre, un dossier rejoint
//!   l'espace de travail, un `.europa-workspace` s'ouvre.

use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::system::{self, ButtonRole, Dialog, DialogButton, DialogKind, DialogResponse};

use super::Workbench;
use crate::workspace::{self, WorkspaceSpec};

impl Workbench {
    pub(super) fn wire_drops(self: &Rc<Self>) {
        self.window.set_accept_file_drops(true);
        let me = Rc::downgrade(self);
        self.window.files_dropped().connect(move |paths| {
            if let Some(me) = me.upgrade() {
                me.on_window_drop(paths);
            }
        });
        let me = Rc::downgrade(self);
        self.sidebar.row_dropped.connect(move |(from, to)| {
            if let Some(me) = me.upgrade() {
                me.on_tree_move(from, to);
            }
        });
        let me = Rc::downgrade(self);
        self.sidebar.files_dropped.connect(move |(dir, paths)| {
            if let Some(me) = me.upgrade() {
                me.on_tree_copy(dir, paths);
            }
        });
    }

    fn on_window_drop(self: &Rc<Self>, paths: &[PathBuf]) {
        for p in paths {
            if WorkspaceSpec::is_workspace_file(p) && p.is_file() {
                return self.open_folder(p);
            }
        }
        for p in paths {
            if p.is_dir() {
                if self.sidebar.roots().iter().any(|r| p.starts_with(r)) {
                    self.sidebar.reveal(p);
                } else {
                    self.add_folder(p);
                }
            } else if p.is_file() {
                self.open(p);
            }
        }
    }

    /// Ligne glissée sur un dossier de l'arborescence : déplacement, après
    /// confirmation (un glissement involontaire est vite arrivé).
    fn on_tree_move(self: &Rc<Self>, from: &Path, to_dir: &Path) {
        let Some(name) = from.file_name() else { return };
        if self.sidebar.is_root(from) || from.parent() == Some(to_dir) || to_dir.starts_with(from) {
            return;
        }
        let to = to_dir.join(name);
        let (shown_from, shown_to) = (self.sidebar.display_path(from), self.sidebar.display_path(to_dir));
        let java = from.extension().is_some_and(|e| e == "java" || e == "kt") || from.is_dir();
        let d = Dialog {
            kind: DialogKind::Question,
            title: format!("Déplacer « {} » ?", name.to_string_lossy()),
            message: format!(
                "{shown_from}\n→ {}/{}{}",
                if shown_to.is_empty() { "." } else { &shown_to },
                name.to_string_lossy(),
                if java { "\n\nLes packages, imports et références Java/Kotlin seront mis à jour." } else { "" }
            ),
            buttons: vec![
                DialogButton { label: "Déplacer".into(), role: ButtonRole::Default },
                DialogButton { label: "Annuler".into(), role: ButtonRole::Cancel },
            ],
            input: None,
        };
        let me = Rc::downgrade(self);
        let from = from.to_path_buf();
        system::show_dialog(self.parent(), d, move |r: DialogResponse| {
            if let (Some(me), Some(0)) = (me.upgrade(), r.button) {
                me.move_path(&from, &to, true);
            }
        });
    }

    /// Fichiers du système déposés sur un dossier de l'arborescence : copiés
    /// dedans (jamais écrasés).
    fn on_tree_copy(self: &Rc<Self>, dir: &Path, paths: &[PathBuf]) {
        let mut copied = Vec::new();
        for p in paths {
            // Déjà dans ce dossier (glissé depuis l'explorateur lui-même).
            if p.parent() == Some(dir) {
                continue;
            }
            match workspace::copy_into(p, dir) {
                Ok(dest) => copied.push(dest),
                Err(e) => return self.show_error(&format!("Impossible de copier « {} »", p.file_name().unwrap_or_default().to_string_lossy()), &e.to_string()),
            }
        }
        if copied.is_empty() {
            return;
        }
        self.files_created(&copied);
        self.sidebar.expand(dir);
        self.sidebar.refresh_tree();
        if let [one] = copied.as_slice() {
            self.sidebar.reveal(one);
        }
        self.status.set_message(&format!("{} élément(s) copié(s) dans {}", copied.len(), self.sidebar.display_path(dir)));
    }
}
