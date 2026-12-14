//! Espaces de travail : un dossier seul, ou un fichier
//! `nom.europa-workspace` qui réunit plusieurs dossiers (projets d'une même
//! équipe, front et back…). L'explorateur, la recherche et « Aller au
//! fichier » couvrent tous les dossiers ; le Core parcourt tout l'espace de
//! travail et active les Mods qu'il demande (pom.xml → Java, .git → Git…).

use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::system::{self, FileDialog, FileDialogMode};
use serde_json::{json, Value};

use super::Workbench;
use crate::workspace::{self, WorkspaceSpec, WORKSPACE_EXT};

impl Workbench {
    /// Dossiers en plus du principal (pour l'hôte des Mods).
    pub(super) fn extra_folders(&self) -> Vec<PathBuf> {
        self.workspace.borrow().folders.iter().skip(1).cloned().collect()
    }

    /// Titre de la fenêtre et de l'explorateur.
    pub(super) fn refresh_workspace_title(&self) {
        let spec = self.workspace.borrow().clone();
        let name = spec.name();
        let subtitle = match (&spec.file, spec.folders.len()) {
            (Some(_), n) => format!("{name} (espace de travail, {n} dossier{})", if n > 1 { "s" } else { "" }),
            (None, _) => name.clone(),
        };
        self.window.set_subtitle(&subtitle);
        self.sidebar.set_workspace_name(&name);
        self.status.project.set_text(name);
    }

    /// Les dossiers ont changé : explorateur, Mods (nouveau parcours) et
    /// fichier de l'espace de travail.
    fn apply_folders(self: &Rc<Self>, folders: Vec<PathBuf>) {
        self.workspace.borrow_mut().folders = folders.clone();
        self.sidebar.set_roots(folders);
        let extra: Vec<String> = self.extra_folders().iter().map(|p| p.to_string_lossy().into_owned()).collect();
        self.post_to_mods(json!({"type": "setFolders", "folders": extra}));
        self.refresh_workspace_title();
        let spec = self.workspace.borrow().clone();
        if spec.file.is_some() {
            if let Err(e) = spec.save() {
                self.show_error("Impossible d'enregistrer l'espace de travail", &e);
            }
        } else if spec.folders.len() > 1 {
            // Plusieurs dossiers sans fichier : on propose de l'enregistrer
            // pour le retrouver (il reste utilisable sans).
            self.save_workspace_as();
        }
    }

    /// « Ajouter un dossier à l'espace de travail… »
    pub fn add_folder_dialog(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        let start = self.sidebar.root().parent().map(Path::to_path_buf);
        let d = FileDialog {
            mode: FileDialogMode::OpenFolder,
            title: "Ajouter un dossier à l'espace de travail".into(),
            directory: start,
            accept_label: Some("Ajouter".into()),
            ..Default::default()
        };
        system::show_file_dialog(self.parent(), d, move |paths| {
            if let (Some(me), Some(dir)) = (me.upgrade(), paths.into_iter().next()) {
                me.add_folder(&dir);
            }
        });
    }

    pub fn add_folder(self: &Rc<Self>, dir: &Path) {
        let dir = workspace::canonical(dir);
        if !dir.is_dir() {
            return self.show_error("Impossible d'ajouter le dossier", &format!("{} n'est pas un dossier.", dir.display()));
        }
        let mut folders = self.workspace.borrow().folders.clone();
        if folders.iter().any(|f| dir.starts_with(f) || f.starts_with(&dir)) {
            return self.show_error(
                "Dossier déjà dans l'espace de travail",
                &format!("{} est déjà affiché (lui-même, un de ses parents ou un de ses sous-dossiers fait partie de l'espace de travail).", dir.display()),
            );
        }
        folders.push(dir.clone());
        self.apply_folders(folders);
        self.panel.log(&format!("Dossier ajouté à l'espace de travail : {}", dir.display()));
        self.status.set_message(&format!("{} ajouté : analyse de l'espace de travail…", dir.file_name().unwrap_or_default().to_string_lossy()));
    }

    pub fn remove_folder(self: &Rc<Self>, dir: &Path) {
        let mut folders = self.workspace.borrow().folders.clone();
        if folders.len() < 2 {
            return;
        }
        folders.retain(|f| f != dir);
        // Les éditeurs de ce dossier restent ouverts : seul l'affichage change.
        self.apply_folders(folders);
        self.status.set_message(&format!("{} retiré de l'espace de travail (rien n'a été supprimé du disque).", dir.file_name().unwrap_or_default().to_string_lossy()));
    }

    /// « Enregistrer l'espace de travail sous… »
    pub fn save_workspace_as(self: &Rc<Self>) {
        let spec = self.workspace.borrow().clone();
        let me = Rc::downgrade(self);
        let d = FileDialog {
            mode: FileDialogMode::Save,
            title: "Enregistrer l'espace de travail".into(),
            directory: Some(spec.file.as_ref().and_then(|f| f.parent().map(Path::to_path_buf)).unwrap_or_else(|| spec.folders[0].clone())),
            file_name: Some(format!("{}.{WORKSPACE_EXT}", spec.name())),
            accept_label: Some("Enregistrer".into()),
            filters: Vec::new(),
        };
        system::show_file_dialog(self.parent(), d, move |paths| {
            let (Some(me), Some(file)) = (me.upgrade(), paths.into_iter().next()) else { return };
            let file = with_workspace_ext(file);
            let mut spec = me.workspace.borrow().clone();
            spec.file = Some(file.clone());
            match spec.save() {
                Ok(()) => {
                    spec.file = Some(workspace::canonical(&file));
                    if !cfg!(test) {
                        crate::recent::add_folder(spec.file.as_ref().unwrap());
                    }
                    *me.workspace.borrow_mut() = spec;
                    me.refresh_workspace_title();
                    me.status.set_message(&format!("Espace de travail enregistré : {}", file.display()));
                }
                Err(e) => me.show_error("Impossible d'enregistrer l'espace de travail", &e),
            }
        });
    }

    /// « Nouvel espace de travail… » : un fichier là où l'utilisateur le
    /// choisit, avec le dossier qui le contient ; EuropaIDE s'y rouvre, et
    /// « Ajouter un dossier » complète l'espace de travail.
    pub fn new_workspace_dialog(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        let d = FileDialog {
            mode: FileDialogMode::Save,
            title: "Nouvel espace de travail".into(),
            directory: self.sidebar.root().parent().map(Path::to_path_buf),
            file_name: Some(format!("mon-espace.{WORKSPACE_EXT}")),
            accept_label: Some("Créer".into()),
            filters: Vec::new(),
        };
        system::show_file_dialog(self.parent(), d, move |paths| {
            let (Some(me), Some(file)) = (me.upgrade(), paths.into_iter().next()) else { return };
            let file = with_workspace_ext(file);
            let dir = file.parent().map(Path::to_path_buf).unwrap_or_default();
            let spec = WorkspaceSpec { file: Some(file.clone()), folders: vec![workspace::canonical(&dir)] };
            match spec.save() {
                Ok(()) => me.open_folder(&file),
                Err(e) => me.show_error("Impossible de créer l'espace de travail", &e),
            }
        });
    }

    /// « Ouvrir un espace de travail… »
    pub fn open_workspace_dialog(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        let d = FileDialog {
            mode: FileDialogMode::OpenFile,
            title: format!("Ouvrir un espace de travail (.{WORKSPACE_EXT})"),
            directory: self.sidebar.root().parent().map(Path::to_path_buf),
            accept_label: Some("Ouvrir".into()),
            ..Default::default()
        };
        system::show_file_dialog(self.parent(), d, move |paths| {
            let (Some(me), Some(file)) = (me.upgrade(), paths.into_iter().next()) else { return };
            if !WorkspaceSpec::is_workspace_file(&file) {
                return me.show_error(
                    "Ce n'est pas un espace de travail",
                    &format!("Choisissez un fichier .{WORKSPACE_EXT} (créé par Fichier › Nouvel espace de travail), ou utilisez Fichier › Ouvrir un dossier."),
                );
            }
            if let Err(e) = WorkspaceSpec::load(&file) {
                return me.show_error("Impossible d'ouvrir l'espace de travail", &e);
            }
            me.open_folder(&file);
        });
    }

    /// Fin du parcours de l'espace de travail par le Core.
    pub(super) fn on_workspace_scanned(&self, e: &Value) {
        let n = |k: &str| e.get(k).and_then(Value::as_u64).unwrap_or(0);
        let truncated = e.get("truncated").and_then(Value::as_bool).unwrap_or(false);
        let folders = n("folders");
        self.panel.log(&format!(
            "Espace de travail analysé : {}{} fichiers et dossiers dans {} dossier{} ({} ms).",
            if truncated { "plus de " } else { "" },
            n("files"),
            folders,
            if folders > 1 { "s" } else { "" },
            n("ms"),
        ));
    }

    /// Mods qui viennent de démarrer : on dit pourquoi (fichier trouvé dans
    /// l'espace de travail, langage d'un document…).
    pub(super) fn report_activations(&self, mods: &[Value]) {
        let text = |m: &Value, k: &str| m.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
        let mut fresh = Vec::new();
        {
            let mut seen = self.activated.borrow_mut();
            for m in mods {
                let (id, state) = (text(m, "id"), text(m, "state"));
                let on = matches!(state.as_str(), "running" | "starting");
                if on && !seen.contains(&id) {
                    seen.push(id);
                    fresh.push((text(m, "name"), text(m, "activatedBy")));
                } else if !on {
                    seen.retain(|s| *s != id);
                }
            }
        }
        if fresh.is_empty() {
            return;
        }
        for (name, why) in &fresh {
            self.panel.log(&format!("Mod {name} activé{}", activation_reason(why)));
        }
        let names: Vec<&str> = fresh.iter().map(|(n, _)| n.as_str()).collect();
        self.status.set_message(&format!("Mods activés pour cet espace de travail : {}", names.join(", ")));
    }
}

/// « : pom.xml trouvé », « : fichier java ouvert »…
pub(super) fn activation_reason(why: &str) -> String {
    match why {
        "" => String::new(),
        "onStartup" => " au démarrage".into(),
        "demande" => " à la demande (commande ou vue)".into(),
        w if w.contains('/') || w.contains('.') => format!(" : {w} trouvé dans l'espace de travail"),
        w => format!(" : fichier {w} ouvert"),
    }
}

fn with_workspace_ext(file: PathBuf) -> PathBuf {
    if WorkspaceSpec::is_workspace_file(&file) {
        file
    } else {
        let mut s = file.into_os_string();
        s.push(format!(".{WORKSPACE_EXT}"));
        PathBuf::from(s)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reasons_are_readable() {
        assert_eq!(activation_reason("service/pom.xml"), " : service/pom.xml trouvé dans l'espace de travail");
        assert_eq!(activation_reason(".git"), " : .git trouvé dans l'espace de travail");
        assert_eq!(activation_reason("java"), " : fichier java ouvert");
        assert_eq!(with_workspace_ext(PathBuf::from("/a/equipe")), PathBuf::from("/a/equipe.europa-workspace"));
    }
}
