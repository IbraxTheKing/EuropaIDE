//! Projets Java et Kotlin dans l'interface : formulaire « Nouveau projet »
//! (Java ou Kotlin, Maven ou Gradle), nouvelle classe et nouveau module
//! depuis l'explorateur. Les fichiers sont écrits par le Mod Java
//! (`java.newProject`, `java.newType`, `java.newModule`).
//!
//! ```text
//!   Nouveau projet
//!   Nom           [demo                ]
//!   Emplacement   [~/EuropaIDEProjects ] [Parcourir…]
//!   Langage       [ Java | Kotlin ]
//!   Construction  [ Maven | Gradle ]
//!   Groupe        [com.example         ]
//!   Dossier : ~/EuropaIDEProjects/demo
//!                                        [Créer le projet]
//! ```

use std::path::{Path, PathBuf};
use std::rc::{Rc, Weak};

use nativeui::prelude::*;
use nativeui::system::{self, ButtonRole, Dialog, DialogButton, DialogInput, DialogKind, FileDialog, FileDialogMode};
use serde_json::{json, Value};

use super::editors::CustomDoc;
use super::Workbench;
use crate::workspace::{self, FolderRole};

/// Genres reconnus en tête du nom saisi (« interface Payable »).
const KINDS: &[&str] = &["class", "interface", "enum", "record", "annotation", "abstract", "data", "object", "sealed"];

fn home() -> PathBuf {
    std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE")).map(PathBuf::from).unwrap_or_else(|| PathBuf::from("."))
}

/// « interface Payable » -> (« interface », « Payable »).
fn split_kind(text: &str) -> (String, String) {
    let t = text.trim();
    if let Some((first, rest)) = t.split_once(char::is_whitespace) {
        if KINDS.contains(&first.to_lowercase().as_str()) {
            return (first.to_lowercase(), rest.trim().to_string());
        }
    }
    ("class".into(), t.to_string())
}

/// Racine de sources Kotlin au-dessus de `dir` ?
fn under_kotlin(dir: &Path) -> bool {
    dir.ancestors().any(|p| p.file_name().is_some_and(|n| n == "kotlin") && matches!(workspace::folder_role(p), FolderRole::Sources | FolderRole::Tests))
}

impl Workbench {
    /// Nouvelle classe dans un dossier de sources : nom (« Facture »,
    /// « modele.Facture », « interface Payable »), puis Java ou Kotlin.
    pub(super) fn prompt_new_class(self: &Rc<Self>, dir: &Path) {
        let kotlin_first = under_kotlin(dir);
        let langs: [(&str, &str); 2] = if kotlin_first { [("Kotlin", "kotlin"), ("Java", "java")] } else { [("Java", "java"), ("Kotlin", "kotlin")] };
        let dialog = Dialog {
            kind: DialogKind::Question,
            title: "Nouvelle classe".into(),
            message: "Nom de la classe, avec un sous-package si besoin (modele.Facture). Commencez par interface, enum, record, object… pour un autre genre.".into(),
            buttons: vec![
                DialogButton { label: langs[0].0.into(), role: ButtonRole::Default },
                DialogButton { label: langs[1].0.into(), role: ButtonRole::Normal },
                DialogButton { label: "Annuler".into(), role: ButtonRole::Cancel },
            ],
            input: Some(DialogInput { text: String::new(), placeholder: "Facture".into(), selection: None }),
        };
        let me = Rc::downgrade(self);
        let dir = dir.to_path_buf();
        system::show_dialog(self.parent(), dialog, move |r| {
            let (Some(me), Some(b)) = (me.upgrade(), r.button) else { return };
            if b > 1 || r.text.trim().is_empty() {
                return;
            }
            let (kind, name) = split_kind(&r.text);
            let args = json!([{"dir": dir.to_string_lossy(), "name": name, "kind": kind, "language": langs[b].1}]);
            me.run_mod_command("java.newType", args, |wb, r| match r {
                Err(e) => wb.show_error("Impossible de créer la classe", &e),
                Ok(v) => {
                    if let Some(p) = v.get("path").and_then(Value::as_str) {
                        let p = PathBuf::from(p);
                        wb.sidebar.reveal(&p);
                        wb.status.set_message(&format!("{} créé", p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default()));
                    }
                }
            });
        });
    }

    /// Nouveau module du projet (Maven ou Gradle, celui du projet) : nom,
    /// puis Java ou Kotlin.
    pub(super) fn prompt_new_module(self: &Rc<Self>) {
        let dialog = Dialog {
            kind: DialogKind::Question,
            title: "Nouveau module".into(),
            message: "Nom du dossier du module ; groupe facultatif devant (com.acme:facturation). Le module est ajouté au pom.xml ou au settings.gradle du projet, avec ses dossiers de sources et de tests.".into(),
            buttons: vec![
                DialogButton { label: "Java".into(), role: ButtonRole::Default },
                DialogButton { label: "Kotlin".into(), role: ButtonRole::Normal },
                DialogButton { label: "Annuler".into(), role: ButtonRole::Cancel },
            ],
            input: Some(DialogInput { text: String::new(), placeholder: "facturation".into(), selection: None }),
        };
        let me = Rc::downgrade(self);
        system::show_dialog(self.parent(), dialog, move |r| {
            let (Some(me), Some(b)) = (me.upgrade(), r.button) else { return };
            if b > 1 || r.text.trim().is_empty() {
                return;
            }
            let args = json!([{"name": r.text.trim(), "kotlin": b == 1}]);
            me.run_mod_command("java.newModule", args, |wb, r| match r {
                Err(e) => wb.show_error("Impossible de créer le module", &e),
                Ok(v) => {
                    if let Some(p) = v.get("path").and_then(Value::as_str) {
                        wb.sidebar.reveal(Path::new(p));
                    }
                    wb.status.set_message("Module créé.");
                }
            });
        });
    }

    /// Formulaire « Nouveau projet » dans un onglet.
    pub fn show_new_project(self: &Rc<Self>) {
        let root = self.sidebar.root();
        let location = if workspace::is_module_dir(&root) || root.join(".git").exists() {
            root.parent().map(Path::to_path_buf).unwrap_or_else(home)
        } else {
            home().join("EuropaIDEProjects")
        };
        let form = NewProjectForm::new(&location, Rc::downgrade(self));
        self.editors.open_custom(Path::new("Nouveau projet"), form, StandardIcon::Add);
    }

    fn create_project(self: &Rc<Self>, target: PathBuf, name: String, kotlin: bool, gradle: bool) {
        self.status.set_message("Création du projet…");
        let args = json!([{"dir": target.to_string_lossy(), "name": name, "kotlin": kotlin, "tool": if gradle { "gradle" } else { "maven" }}]);
        let me = self.self_weak();
        self.run_mod_command("java.newProject", args, move |wb, r| match r {
            Err(e) => wb.show_error("Impossible de créer le projet", &e),
            Ok(v) => {
                let main = v.get("path").and_then(Value::as_str).map(PathBuf::from);
                if let Some(me) = me.upgrade() {
                    me.open_folder_and_file(&target, main.as_deref());
                }
            }
        });
    }
}

/// Formulaire du nouveau projet.
struct NewProjectForm {
    root: VBoxLayout,
    name: LineEdit,
    location: LineEdit,
    language: SegmentedControl,
    tool: SegmentedControl,
    group: LineEdit,
    target: Label,
    workbench: Weak<Workbench>,
}

impl NewProjectForm {
    fn new(location: &Path, workbench: Weak<Workbench>) -> Rc<Self> {
        let root = VBoxLayout::with_spacing(14);
        root.set_alignment(Align::Center, Align::Start);
        root.set_contents_margins(40, 32, 40, 32);
        let head = HBoxLayout::with_spacing(12);
        head.add_widget(&Icon::sized(StandardIcon::Code, 32));
        let titles = VBoxLayout::with_spacing(2);
        titles.add_widget(&Label::styled("Nouveau projet", TextStyle::Title));
        let sub = Label::new("Java ou Kotlin, avec Maven ou Gradle : sources, tests JUnit 5 et classe principale prêts à lancer.");
        sub.set_tone(Tone::Dim);
        titles.add_widget(&sub);
        head.add_widget(&titles);
        root.add_widget(&head);

        let grid = GridLayout::new();
        grid.set_horizontal_spacing(16);
        grid.set_vertical_spacing(10);
        let label = |t: &str| {
            let l = Label::new(t);
            l.set_fixed_width(110);
            l
        };
        let name = LineEdit::new();
        name.set_text("demo");
        name.set_minimum_size(320, -1);
        grid.add_widget(&label("Nom"), 0, 0);
        grid.add_widget(&name, 0, 1);

        let loc_row = HBoxLayout::with_spacing(6);
        let location_edit = LineEdit::new();
        location_edit.set_text(location.display().to_string());
        location_edit.set_minimum_size(320, -1);
        loc_row.add_widget(&location_edit);
        let browse = PushButton::new("Parcourir…");
        loc_row.add_widget(&browse);
        grid.add_widget(&label("Emplacement"), 1, 0);
        grid.add_widget(&loc_row, 1, 1);

        let language = SegmentedControl::new(&["Java", "Kotlin"]);
        language.set_current_index(Some(0));
        grid.add_widget(&label("Langage"), 2, 0);
        let language_row = HBoxLayout::with_spacing(0);
        language_row.add_widget(&language);
        language_row.add_stretch();
        grid.add_widget(&language_row, 2, 1);

        let tool = SegmentedControl::new(&["Maven", "Gradle"]);
        tool.set_current_index(Some(0));
        grid.add_widget(&label("Construction"), 3, 0);
        let tool_row = HBoxLayout::with_spacing(0);
        tool_row.add_widget(&tool);
        tool_row.add_stretch();
        grid.add_widget(&tool_row, 3, 1);

        let group = LineEdit::new();
        group.set_text("com.example");
        grid.add_widget(&label("Groupe"), 4, 0);
        grid.add_widget(&group, 4, 1);
        root.add_widget(&grid);

        let target = Label::new("");
        target.set_tone(Tone::Dim);
        root.add_widget(&target);

        let actions = HBoxLayout::with_spacing(8);
        actions.set_alignment(Align::End, Align::Center);
        let create = PushButton::new("Créer le projet");
        create.set_style(ButtonStyle::Accent);
        actions.add_widget(&create);
        root.add_widget(&actions);

        let me = Rc::new(Self { root, name, location: location_edit, language, tool, group, target, workbench });
        me.update_target();
        for edit in [&me.name, &me.location] {
            let w = Rc::downgrade(&me);
            edit.text_changed().connect(move |_| {
                if let Some(me) = w.upgrade() {
                    me.update_target();
                }
            });
        }
        let w = Rc::downgrade(&me);
        me.name.return_pressed().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.create();
            }
        });
        let w = Rc::downgrade(&me);
        create.clicked().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.create();
            }
        });
        let w = Rc::downgrade(&me);
        browse.clicked().connect(move |_| {
            let Some(me) = w.upgrade() else { return };
            let start = PathBuf::from(me.location.text());
            let d = FileDialog {
                mode: FileDialogMode::OpenFolder,
                title: "Emplacement du projet".into(),
                directory: Some(if start.is_dir() { start } else { home() }),
                accept_label: Some("Choisir".into()),
                ..Default::default()
            };
            let w2 = Rc::downgrade(&me);
            system::show_file_dialog(None, d, move |paths| {
                if let (Some(me), Some(p)) = (w2.upgrade(), paths.into_iter().next()) {
                    me.location.set_text(p.display().to_string());
                }
            });
        });
        me
    }

    fn target_dir(&self) -> PathBuf {
        let loc = self.location.text();
        let loc = loc.trim();
        let base = if let Some(rest) = loc.strip_prefix("~") { home().join(rest.trim_start_matches(['/', '\\'])) } else { PathBuf::from(loc) };
        base.join(self.name.text().trim())
    }

    fn update_target(&self) {
        self.target.set_text(&format!("Le projet sera créé dans {}", self.target_dir().display()));
    }

    fn create(&self) {
        let Some(wb) = self.workbench.upgrade() else { return };
        let name = self.name.text().trim().to_string();
        if name.is_empty() || workspace::check_name(&name, false).is_err() {
            return wb.show_error("Nom invalide", "Le nom du projet devient le nom de son dossier : lettres, chiffres, - _ .");
        }
        let group = self.group.text().trim().to_string();
        let spec = if group.is_empty() { name } else { format!("{group}:{name}") };
        wb.create_project(self.target_dir(), spec, self.language.current_index() == Some(1), self.tool.current_index() == Some(1));
    }
}

impl CustomDoc for NewProjectForm {
    fn widget(&self) -> &VBoxLayout {
        &self.root
    }
    fn is_modified(&self) -> bool {
        false
    }
    fn save(&self, _: &Path) -> Result<(), String> {
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn kind_prefix() {
        assert_eq!(split_kind("interface Payable"), ("interface".into(), "Payable".into()));
        assert_eq!(split_kind(" modele.Facture "), ("class".into(), "modele.Facture".into()));
        assert_eq!(split_kind("Data Point"), ("data".into(), "Point".into()));
    }
}
