//! Gestion des fichiers depuis l'interface : nouveau fichier ou dossier,
//! renommage, mise à la corbeille, ouverture de fichiers et de dossiers,
//! fermeture avec documents non enregistrés.
//!
//! Les questions passent par les dialogues natifs de NativeUI
//! (`AdwAlertDialog`, `ContentDialog`, `NSAlert`) et les sélecteurs de
//! fichiers du système ; les écritures sur disque par `workspace`.

use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::prelude::*;
use nativeui::system::{self, ButtonRole, Dialog, DialogButton, DialogInput, DialogKind, FileDialog, FileDialogMode};

use super::sidebar::{rel, ExplorerCommand};
use super::Workbench;
use crate::{lsp, workspace};
use serde_json::{json, Value};

/// Contenu initial d'un nouveau fichier : `(fichier, racine) -> texte`.
pub type FileTemplate = Rc<dyn Fn(&Path, &Path) -> String>;

impl Workbench {
    pub(super) fn wire_files(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.sidebar.explorer_command.connect(move |c| {
            if let Some(me) = me.upgrade() {
                me.run_explorer_command(c.clone());
            }
        });
        let me = Rc::downgrade(self);
        self.editors.welcome_command.connect(move |c| {
            let Some(me) = me.upgrade() else { return };
            match c.strip_prefix("recent:") {
                Some(dir) => me.open_folder(Path::new(dir)),
                None => me.trigger_action(c),
            }
        });
        let me = Rc::downgrade(self);
        self.window.close_requested().connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.request_quit();
            }
        });
        self.window.set_confirm_close(true);
    }

    /// Enregistre le contenu initial des fichiers d'extension `ext` créés
    /// depuis l'explorateur (déclaration de package Java/Kotlin…).
    pub fn register_file_template(&self, ext: &str, f: impl Fn(&Path, &Path) -> String + 'static) {
        self.file_templates.borrow_mut().insert(ext.trim_start_matches('.').to_lowercase(), Rc::new(f));
    }

    fn run_explorer_command(self: &Rc<Self>, c: ExplorerCommand) {
        match c {
            ExplorerCommand::NewFile(dir) => self.prompt_new_file(&dir),
            ExplorerCommand::NewFolder(dir) => self.prompt_new_folder(&dir),
            ExplorerCommand::Open(p) => self.open(&p),
            ExplorerCommand::NewClass(dir) => self.prompt_new_class(&dir),
            ExplorerCommand::NewModule => self.prompt_new_module(),
            ExplorerCommand::Rename(p) => self.prompt_rename(&p),
            ExplorerCommand::Move(p) => self.prompt_move(&p),
            ExplorerCommand::Delete(p) => self.confirm_delete(&p),
            ExplorerCommand::AddFolder => self.add_folder_dialog(),
            ExplorerCommand::RemoveFolder(p) => self.remove_folder(&p),
            ExplorerCommand::SetRunTarget(p) => self.set_run_target(Some(p)),
            ExplorerCommand::ModCommand(cmd, p) => self.run_contributed(&cmd, serde_json::json!([p.to_string_lossy()])),
            ExplorerCommand::Reveal(p) => {
                if let Err(e) = system::reveal_in_file_manager(&p) {
                    self.show_error("Impossible d'afficher l'élément", &e);
                }
            }
        }
    }

    pub(super) fn parent(&self) -> Option<&dyn Widget> {
        Some(&self.window)
    }

    pub(super) fn show_error_raw(&self, title: &str, message: &str) {
        self.panel.log(&format!("{title} : {message}"));
        let d = Dialog {
            kind: DialogKind::Error,
            title: title.into(),
            message: message.into(),
            buttons: vec![DialogButton { label: "OK".into(), role: ButtonRole::Default }],
            input: None,
        };
        system::show_dialog(self.parent(), d, |_| {});
    }

    /// Dossier visé par les commandes « Nouveau… » du menu Fichier.
    pub(super) fn new_item_dir(&self) -> PathBuf {
        self.sidebar.target_dir()
    }

    /// Demande le nom d'un nouveau fichier dans `dir` (« / » crée des
    /// sous-dossiers), le crée avec son contenu initial et l'ouvre.
    pub fn prompt_new_file(self: &Rc<Self>, dir: &Path) {
        self.prompt_name(dir, "Nouveau fichier", "nom.ext", String::new(), true);
    }

    pub fn prompt_new_folder(self: &Rc<Self>, dir: &Path) {
        self.prompt_name(dir, "Nouveau dossier", "nom", String::new(), false);
    }

    fn prompt_name(self: &Rc<Self>, dir: &Path, title: &str, placeholder: &str, text: String, file: bool) {
        let root = self.sidebar.root();
        let where_ = if dir == root { self.sidebar.root().file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default() } else { rel(&root, dir) };
        let message = format!("Dans {where_}. Utilisez « / » pour créer des sous-dossiers.");
        let me = Rc::downgrade(self);
        let (dir, title_s, ph) = (dir.to_path_buf(), title.to_string(), placeholder.to_string());
        let input = DialogInput { text, placeholder: placeholder.into(), selection: None };
        system::ask_text(self.parent(), title, &message, "Créer", input, move |name| {
            let (Some(me), Some(name)) = (me.upgrade(), name) else { return };
            let name = name.trim().trim_matches('/').to_string();
            if let Err(e) = workspace::check_name(&name, true) {
                // Redemande, avec le texte saisi.
                let me2 = me.clone();
                let (dir2, t2, ph2, n2) = (dir.clone(), title_s.clone(), ph.clone(), name.clone());
                system::show_dialog(
                    me.parent(),
                    Dialog {
                        kind: DialogKind::Error,
                        title: "Nom invalide".into(),
                        message: e,
                        buttons: vec![DialogButton { label: "OK".into(), role: ButtonRole::Default }],
                        input: None,
                    },
                    move |_| me2.prompt_name(&dir2, &t2, &ph2, n2, file),
                );
                return;
            }
            let path = dir.join(&name);
            if file {
                me.create_file(&path);
            } else {
                match workspace::create_dir(&path) {
                    Ok(()) => {
                        me.files_created(std::slice::from_ref(&path));
                        me.sidebar.expand(&path);
                        me.sidebar.set_focused(Some(path.clone()));
                        me.sidebar.refresh_tree();
                        me.status.set_message(&format!("Dossier {} créé", rel(&me.sidebar.root(), &path)));
                    }
                    Err(e) => me.show_error("Impossible de créer le dossier", &e.to_string()),
                }
            }
        });
    }

    /// Crée `path` avec le contenu de son modèle, puis l'ouvre.
    pub fn create_file(&self, path: &Path) {
        let root = self.sidebar.root();
        let ext = path.extension().map(|e| e.to_string_lossy().to_lowercase()).unwrap_or_default();
        let template = self.file_templates.borrow().get(&ext).cloned();
        let contents = template.map(|t| t(path, &root)).unwrap_or_default();
        match workspace::create_file(path, &contents) {
            Ok(()) => {
                if let Some(parent) = path.parent() {
                    self.sidebar.expand(parent);
                }
                self.sidebar.set_focused(Some(path.to_path_buf()));
                self.sidebar.refresh_tree();
                self.sidebar.file_created.emit(&path.to_path_buf());
                self.open(path);
                self.status.set_message(&format!("{} créé", rel(&root, path)));
            }
            Err(e) => self.show_error("Impossible de créer le fichier", &e.to_string()),
        }
    }

    /// Renomme un fichier ou un dossier ; le nom est présélectionné sans son
    /// extension, comme dans le gestionnaire de fichiers.
    pub fn prompt_rename(self: &Rc<Self>, path: &Path) {
        if self.sidebar.is_root(path) {
            return;
        }
        let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        let stem = if path.is_dir() { name.chars().count() } else { name.rfind('.').filter(|&i| i > 0).map(|i| name[..i].chars().count()).unwrap_or(name.chars().count()) };
        let input = DialogInput { text: name.clone(), placeholder: String::new(), selection: Some((0, stem)) };
        let me = Rc::downgrade(self);
        let from = path.to_path_buf();
        system::ask_text(self.parent(), &format!("Renommer « {name} »"), "", "Renommer", input, move |new| {
            let (Some(me), Some(new)) = (me.upgrade(), new) else { return };
            let new = new.trim().to_string();
            if new == name {
                return;
            }
            if let Err(e) = workspace::check_name(&new, false) {
                me.show_error("Nom invalide", &e);
                return;
            }
            let to = from.with_file_name(&new);
            me.move_path(&from, &to, false);
        });
    }

    /// « Déplacer vers… » : choix du dossier de destination.
    pub fn prompt_move(self: &Rc<Self>, path: &Path) {
        if self.sidebar.is_root(path) {
            return;
        }
        let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        let d = FileDialog {
            mode: FileDialogMode::OpenFolder,
            title: format!("Déplacer « {name} » vers…"),
            directory: path.parent().map(Path::to_path_buf),
            accept_label: Some("Déplacer ici".into()),
            ..Default::default()
        };
        let me = Rc::downgrade(self);
        let from = path.to_path_buf();
        system::show_file_dialog(self.parent(), d, move |paths| {
            let (Some(me), Some(dir)) = (me.upgrade(), paths.into_iter().next()) else { return };
            let to = dir.join(from.file_name().unwrap_or_default());
            if to != from {
                me.move_path(&from, &to, true);
            }
        });
    }

    /// Déplace ou renomme un fichier ou un dossier en mettant le code à
    /// jour : le serveur Java (`workspace/willRenameFiles`) change le
    /// package des classes déplacées, le nom de la classe d'un fichier
    /// renommé et les imports et références des autres fichiers.
    pub fn move_path(self: &Rc<Self>, from: &Path, to: &Path, moved: bool) {
        if to.starts_with(from) {
            return self.show_error("Déplacement impossible", "Un dossier ne peut pas être déplacé dans lui-même.");
        }
        if to.exists() && !from.to_string_lossy().eq_ignore_ascii_case(&to.to_string_lossy()) {
            return self.show_error("Déplacement impossible", &format!("{} existe déjà.", to.display()));
        }
        if !refactorable(from) {
            return self.finish_move(from, to, moved, 0);
        }
        // Le serveur lit le disque pour les fichiers fermés.
        if !self.editors.unsaved().is_empty() {
            self.editors.save_all();
        }
        self.status.set_message("Refactorisation…");
        let (f, t) = (from.to_path_buf(), to.to_path_buf());
        let me = Rc::downgrade(self);
        let target = json!({"language": "java", "document": false});
        let to_other_dir = from.parent() != to.parent() && from.file_name() == to.file_name();
        if to_other_dir && from.is_file() {
            // Classe déplacée dans un autre package : refactorisation
            // « Move » de JDT LS (package, imports, références).
            let Some(dest) = to.parent() else { return };
            let params = json!({"moveKind": "moveResource", "sourceUris": [lsp::path_to_uri(from)], "destination": lsp::path_to_uri(dest), "updateReferences": true});
            self.lsp_request_with(target, "java/move", params, move |wb, r| {
                let Some(me) = me.upgrade() else { return };
                let touched = match r {
                    Ok(v) => match v.get("edit").filter(|e| e.is_object()) {
                        Some(edit) => wb.apply_workspace_edit(edit),
                        None => {
                            let why = v.get("errorMessage").and_then(Value::as_str).unwrap_or("aucune modification proposée");
                            wb.panel.log(&format!("Refactorisation du déplacement impossible ({why}) : déplacement simple."));
                            0
                        }
                    },
                    Err(e) => {
                        wb.panel.log(&format!("Refactorisation indisponible ({e}) : déplacement simple."));
                        0
                    }
                };
                me.finish_move(&f, &t, moved, touched);
            });
            return;
        }
        // Renommage (classe renommée avec son fichier) ou dossier (package).
        let params = json!({"files": [{"oldUri": lsp::path_to_uri(from), "newUri": lsp::path_to_uri(to)}]});
        self.lsp_request_with(target, "workspace/willRenameFiles", params, move |wb, r| {
            let Some(me) = me.upgrade() else { return };
            let touched = match r {
                Ok(edit) if edit.is_object() => wb.apply_workspace_edit(&edit),
                Ok(_) => 0,
                Err(e) => {
                    wb.panel.log(&format!("Refactorisation indisponible ({e}) : déplacement simple."));
                    0
                }
            };
            me.finish_move(&f, &t, moved, touched);
        });
    }

    fn finish_move(self: &Rc<Self>, from: &Path, to: &Path, moved: bool, touched: usize) {
        let name = from.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        // La refactorisation a pu déplacer le fichier elle-même.
        let done = if !from.exists() && to.exists() { Ok(()) } else { workspace::rename(from, to) };
        match done {
            Ok(()) => {
                self.file_renamed(from, to);
                self.sidebar.renamed(from, to);
                self.editors.path_renamed(from, to);
                // Les documents ouverts modifiés par la refactorisation sont
                // enregistrés, comme les fichiers fermés écrits sur le disque.
                if touched > 0 {
                    self.editors.save_all();
                }
                self.refresh_status();
                let what = if moved { format!("{name} déplacé vers {}", to.parent().map(|p| rel(&self.sidebar.root(), p)).unwrap_or_default()) } else { format!("{name} renommé en {}", to.file_name().unwrap_or_default().to_string_lossy()) };
                let refs = if touched > 1 { format!(" ({} fichiers mis à jour)", touched) } else { String::new() };
                self.status.set_message(&format!("{what}{refs}"));
            }
            Err(e) => self.show_error(if moved { "Impossible de déplacer" } else { "Impossible de renommer" }, &e.to_string()),
        }
    }

    /// Met un élément à la corbeille après confirmation (suppression
    /// définitive proposée si la corbeille est indisponible).
    pub fn confirm_delete(self: &Rc<Self>, path: &Path) {
        if self.sidebar.is_root(path) {
            return;
        }
        let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        let what = if path.is_dir() { "Le dossier et son contenu seront placés" } else { "Le fichier sera placé" };
        let me = Rc::downgrade(self);
        let p = path.to_path_buf();
        system::confirm(self.parent(), &format!("Supprimer « {name} » ?"), &format!("{what} dans la corbeille."), "Mettre à la corbeille", move |ok| {
            let Some(me) = me.upgrade().filter(|_| ok) else { return };
            match system::move_to_trash(&p) {
                Ok(()) => me.after_delete(&p, &name),
                Err(e) => {
                    let me2 = me.clone();
                    let (p2, n2) = (p.clone(), name.clone());
                    system::confirm(
                        me.parent(),
                        "Impossible de mettre à la corbeille",
                        &format!("{e}\n\nSupprimer « {name} » définitivement ? Cette action est irréversible."),
                        "Supprimer définitivement",
                        move |ok| {
                            if !ok {
                                return;
                            }
                            let r = if p2.is_dir() { std::fs::remove_dir_all(&p2) } else { std::fs::remove_file(&p2) };
                            match r {
                                Ok(()) => me2.after_delete(&p2, &n2),
                                Err(e) => me2.show_error("Impossible de supprimer", &e.to_string()),
                            }
                        },
                    );
                }
            }
        });
    }

    fn after_delete(&self, path: &Path, name: &str) {
        self.files_deleted(&[path.to_path_buf()]);
        self.sidebar.removed(path);
        self.editors.path_deleted(path);
        self.refresh_status();
        self.status.set_message(&format!("{name} mis à la corbeille"));
    }

    // ── Ouvrir ──

    pub(super) fn open_file_dialog(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        let d = FileDialog { mode: FileDialogMode::OpenFiles, title: "Ouvrir un fichier".into(), directory: Some(self.sidebar.target_dir()), ..Default::default() };
        system::show_file_dialog(self.parent(), d, move |paths| {
            let Some(me) = me.upgrade() else { return };
            for p in paths {
                if p.is_file() {
                    me.open(&p);
                }
            }
        });
    }

    pub(super) fn open_folder_dialog(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        let start = self.sidebar.root().parent().map(Path::to_path_buf);
        let d = FileDialog { mode: FileDialogMode::OpenFolder, title: "Ouvrir un dossier".into(), directory: start, accept_label: Some("Ouvrir".into()), ..Default::default() };
        system::show_file_dialog(self.parent(), d, move |paths| {
            if let (Some(me), Some(dir)) = (me.upgrade(), paths.into_iter().next()) {
                me.open_folder(&dir);
            }
        });
    }

    /// Ouvre un autre dossier : EuropaIDE se relance dessus (Mods et
    /// serveurs de langage repartent proprement), après avoir proposé
    /// d'enregistrer les documents modifiés.
    pub fn open_folder(self: &Rc<Self>, dir: &Path) {
        self.open_folder_and_file(dir, None);
    }

    /// Ouvre un dossier et, dedans, un fichier (nouveau projet).
    pub fn open_folder_and_file(self: &Rc<Self>, dir: &Path, file: Option<&Path>) {
        let dir = workspace::canonical(dir);
        let is_ws_file = workspace::WorkspaceSpec::is_workspace_file(&dir) && dir.is_file();
        if dir == self.current_location() || (!dir.is_dir() && !is_ws_file) {
            if let Some(f) = file {
                self.open(f);
            }
            return;
        }
        let file = file.map(Path::to_path_buf);
        let me = Rc::downgrade(self);
        self.editors.confirm_discard_all(move |ok| {
            let Some(me) = me.upgrade().filter(|_| ok) else { return };
            let exe = match std::env::current_exe() {
                Ok(e) => e,
                Err(e) => return me.show_error("Impossible d'ouvrir le dossier", &e.to_string()),
            };
            let mut cmd = std::process::Command::new(exe);
            cmd.arg(&dir);
            if let Some(f) = &file {
                cmd.arg(f);
            }
            match cmd.spawn() {
                Ok(_) => me.quit_now(),
                Err(e) => me.show_error("Impossible d'ouvrir le dossier", &e.to_string()),
            }
        });
    }

    // ── Quitter ──

    /// Quitter (menu, fermeture de la fenêtre) : propose d'enregistrer les
    /// documents modifiés, puis ferme.
    pub fn request_quit(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.editors.confirm_discard_all(move |ok| {
            if let Some(me) = me.upgrade().filter(|_| ok) {
                me.quit_now();
            }
        });
    }

    fn quit_now(&self) {
        self.shutdown_mods();
        self.window.set_confirm_close(false);
        self.window.close();
        if let Some(app) = Application::instance() {
            app.quit();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::{headless_app, TempDir};
    use nativeui_platform::{Mutation, UiEvent};

    #[test]
    fn new_file_uses_template_and_opens_it() {
        let (_app, b) = headless_app();
        let d = TempDir::new();
        let wb = Workbench::new(d.0.clone(), "0.1.0".into());
        wb.register_file_template("java", |file, root| {
            let pkg = file.parent().and_then(|p| p.strip_prefix(root).ok()).map(|p| p.iter().map(|c| c.to_string_lossy().into_owned()).collect::<Vec<_>>().join(".")).unwrap_or_default();
            format!("package {pkg};\n")
        });
        wb.run_explorer_command(ExplorerCommand::NewFile(d.0.clone()));
        assert_eq!(b.dialog_title().as_deref(), Some("Nouveau fichier"));
        // Nom invalide : message d'erreur, puis la question revient.
        assert!(b.answer_dialog(Some(0), "a:b"));
        assert_eq!(b.dialog_title().as_deref(), Some("Nom invalide"));
        assert!(b.answer_dialog(Some(0), ""));
        assert!(b.answer_dialog(Some(0), "com/acme/Hello.java"));
        let file = d.0.join("com/acme/Hello.java");
        assert_eq!(std::fs::read_to_string(&file).unwrap(), "package com.acme;\n");
        assert_eq!(wb.editors.current_path().as_deref(), Some(file.as_path()));

        // Un fichier existant n'est pas écrasé.
        wb.prompt_new_file(&d.0.join("com/acme"));
        assert!(b.answer_dialog(Some(0), "Hello.java"));
        assert_eq!(b.dialog_title().as_deref(), Some("Impossible de créer le fichier"));
        assert_eq!(std::fs::read_to_string(&file).unwrap(), "package com.acme;\n");
    }

    #[test]
    fn rename_follows_open_editor_and_delete_closes_it() {
        let (_app, b) = headless_app();
        let d = TempDir::new();
        std::fs::create_dir_all(d.0.join("src")).unwrap();
        let file = d.0.join("src/main.cpp");
        std::fs::write(&file, "int main() {}\n").unwrap();
        let wb = Workbench::new(d.0.clone(), "0.1.0".into());
        wb.open(&file);

        wb.prompt_rename(&file);
        let sel = b.dialogs.borrow()[0].0.input.as_ref().unwrap().selection;
        assert_eq!(sel, Some((0, 4)), "nom présélectionné sans l'extension");
        assert!(b.answer_dialog(Some(0), "app.cpp"));
        let renamed = d.0.join("src/app.cpp");
        assert!(renamed.is_file() && !file.exists());
        assert_eq!(wb.editors.current_path().as_deref(), Some(renamed.as_path()));
        assert_eq!(wb.editors.tabs.tab(wb.editors.tabs.current_index().unwrap()).unwrap().title, "app.cpp");

        // Dossier renommé : le document suit.
        wb.prompt_rename(&d.0.join("src"));
        assert!(b.answer_dialog(Some(0), "source"));
        let moved = d.0.join("source/app.cpp");
        assert_eq!(wb.editors.current_path().as_deref(), Some(moved.as_path()));

        // Annuler ne supprime rien ; confirmer met à la corbeille et ferme l'onglet.
        wb.confirm_delete(&moved);
        assert!(b.answer_dialog(Some(1), ""));
        assert!(moved.exists());
        wb.confirm_delete(&moved);
        assert!(b.answer_dialog(Some(0), ""));
        assert!(!moved.exists());
        assert_eq!(*b.trashed.borrow(), vec![moved]);
        assert_eq!(wb.editors.tabs.count(), 1, "seule la page d'accueil reste");
    }

    #[test]
    fn closing_window_asks_to_save() {
        let (_app, b) = headless_app();
        let d = TempDir::new();
        let file = d.0.join("a.txt");
        std::fs::write(&file, "a\n").unwrap();
        let wb = Workbench::new(d.0.clone(), "0.1.0".into());
        wb.open(&file);
        let canvas = wb.editors.current_editor().unwrap().canvas.widget_id();
        b.fire(UiEvent::TextInput(canvas, "x".into()));
        b.take_log();

        let closed = |b: &nativeui_core::testing::RecordingBackend| b.take_log().iter().any(|m| matches!(m, Mutation::Close { .. }));
        b.fire(UiEvent::CloseRequested(wb.window.widget_id()));
        assert!(b.dialog_title().unwrap().contains("a.txt"));
        assert!(b.answer_dialog(Some(2), ""), "Annuler");
        assert!(!closed(&b));

        b.fire(UiEvent::CloseRequested(wb.window.widget_id()));
        assert!(b.answer_dialog(Some(0), ""), "Enregistrer");
        assert_eq!(std::fs::read_to_string(&file).unwrap(), "xa\n");
        assert!(closed(&b));
    }
}

/// Le serveur Java sait mettre le code à jour : fichier .java, ou dossier
/// (package) qui en contient.
fn refactorable(path: &Path) -> bool {
    if path.is_dir() {
        return walk_has_java(path, 0);
    }
    path.extension().is_some_and(|e| e == "java")
}

fn walk_has_java(dir: &Path, depth: usize) -> bool {
    if depth > 12 {
        return false;
    }
    let Ok(rd) = std::fs::read_dir(dir) else { return false };
    rd.flatten().any(|e| {
        let p = e.path();
        if p.is_dir() { walk_has_java(&p, depth + 1) } else { p.extension().is_some_and(|x| x == "java") }
    })
}
