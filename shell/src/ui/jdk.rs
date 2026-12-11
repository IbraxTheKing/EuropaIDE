//! Page « JDK du projet » : JDK installés détectés par le Mod Java
//! (`java.listJdks`), choix du JDK qui compile et exécute le projet
//! (`java.setProjectJdk`), JDK pris dans un dossier, ou téléchargement d'un
//! Eclipse Temurin de la version voulue (`java.downloadJdk`).
//!
//! ```text
//!   JDK du projet
//!   ┌───────────────────────────────────────────────┐
//!   │ ✓ Java 21.0.5 — Eclipse Adoptium              │
//!   │   /usr/lib/jvm/temurin-21                     │
//!   │   Java 17.0.12 — Oracle Corporation           │
//!   └───────────────────────────────────────────────┘
//!   [Utiliser ce JDK] [Ajouter depuis un dossier…] [JDK par défaut]
//!   Télécharger Eclipse Temurin [25 ▾] [Télécharger]
//! ```

use std::cell::RefCell;
use std::path::{Path, PathBuf};
use std::rc::{Rc, Weak};

use nativeui::prelude::*;
use nativeui::system::{self, FileDialog, FileDialogMode};
use serde_json::{json, Value};

use super::editors::CustomDoc;
use super::Workbench;

/// Versions proposées au téléchargement (LTS d'abord).
const VERSIONS: &[u32] = &[25, 21, 17, 11, 8];

/// JDK détecté sur la machine.
#[derive(Clone, Debug, PartialEq)]
struct Jdk {
    home: String,
    version: String,
    vendor: String,
}

impl Workbench {
    /// Ouvre (ou réactive) la page de choix du JDK.
    pub fn show_jdk_page(self: &Rc<Self>) {
        let form = JdkForm::new(Rc::downgrade(self));
        self.editors.open_custom(Path::new("JDK du projet"), form.clone(), StandardIcon::Settings);
        form.reload();
    }
}

struct JdkForm {
    root: VBoxLayout,
    list: ListWidget,
    jdks: RefCell<Vec<Jdk>>,
    current: RefCell<String>,
    versions: ComboBox,
    info: Label,
    workbench: Weak<Workbench>,
}

impl JdkForm {
    fn new(workbench: Weak<Workbench>) -> Rc<Self> {
        let root = VBoxLayout::with_spacing(12);
        root.set_contents_margins(40, 28, 40, 28);
        let head = HBoxLayout::with_spacing(12);
        head.add_widget(&Icon::sized(StandardIcon::Settings, 32));
        let titles = VBoxLayout::with_spacing(2);
        titles.add_widget(&Label::styled("JDK du projet", TextStyle::Title));
        let sub = Label::new("Le JDK choisi compile, analyse et exécute ce projet (serveur Java, Maven, Gradle, débogueur).");
        sub.set_tone(Tone::Dim);
        titles.add_widget(&sub);
        head.add_widget(&titles);
        root.add_widget(&head);

        let list = ListWidget::new();
        list.set_compact(true);
        list.set_minimum_size(520, 200);
        list.set_vexpand(true);
        root.add_widget(&list);

        let actions = HBoxLayout::with_spacing(8);
        let use_it = PushButton::new("Utiliser ce JDK");
        use_it.set_style(ButtonStyle::Accent);
        let add = PushButton::new("Ajouter depuis un dossier…");
        let reset = PushButton::new("JDK par défaut");
        actions.add_widget(&use_it);
        actions.add_widget(&add);
        actions.add_widget(&reset);
        actions.add_stretch();
        root.add_widget(&actions);

        let download_row = HBoxLayout::with_spacing(8);
        let dl_label = Label::new("Télécharger Eclipse Temurin");
        dl_label.set_alignment(Align::Start, Align::Center);
        download_row.add_widget(&dl_label);
        let labels: Vec<String> = VERSIONS.iter().map(|v| format!("Java {v}")).collect();
        let versions = ComboBox::new(&labels.iter().map(String::as_str).collect::<Vec<_>>());
        versions.set_current_index(Some(0));
        download_row.add_widget(&versions);
        let download = PushButton::new("Télécharger et utiliser");
        download_row.add_widget(&download);
        download_row.add_stretch();
        root.add_widget(&download_row);

        let info = Label::new("Recherche des JDK installés…");
        info.set_tone(Tone::Dim);
        root.add_widget(&info);

        let me = Rc::new(Self {
            root,
            list,
            jdks: RefCell::new(Vec::new()),
            current: RefCell::new(String::new()),
            versions,
            info,
            workbench,
        });
        let w = Rc::downgrade(&me);
        use_it.clicked().connect(move |_| {
            let Some(me) = w.upgrade() else { return };
            let home = me.list.current_row().and_then(|i| me.jdks.borrow().get(i).map(|j| j.home.clone()));
            match home {
                Some(h) => me.set_jdk(&h),
                None => me.info.set_text("Choisissez un JDK dans la liste."),
            }
        });
        let w = Rc::downgrade(&me);
        reset.clicked().connect(move |_| {
            if let Some(me) = w.upgrade() {
                me.set_jdk("");
            }
        });
        let w = Rc::downgrade(&me);
        add.clicked().connect(move |_| {
            let Some(me) = w.upgrade() else { return };
            let d = FileDialog {
                mode: FileDialogMode::OpenFolder,
                title: "Dossier du JDK (celui qui contient bin)".into(),
                accept_label: Some("Choisir".into()),
                ..Default::default()
            };
            let w2 = Rc::downgrade(&me);
            system::show_file_dialog(None, d, move |paths| {
                if let (Some(me), Some(p)) = (w2.upgrade(), paths.into_iter().next()) {
                    me.set_jdk(&p.to_string_lossy());
                }
            });
        });
        let w = Rc::downgrade(&me);
        download.clicked().connect(move |_| {
            let Some(me) = w.upgrade() else { return };
            let major = me.versions.current_index().and_then(|i| VERSIONS.get(i).copied()).unwrap_or(VERSIONS[0]);
            me.download(major);
        });
        me
    }

    fn reload(self: &Rc<Self>) {
        let Some(wb) = self.workbench.upgrade() else { return };
        let w = Rc::downgrade(self);
        wb.run_mod_command("java.listJdks", json!([]), move |_, r| {
            let Some(me) = w.upgrade() else { return };
            match r {
                Err(e) => me.info.set_text(&format!("Impossible de lister les JDK : {e}")),
                Ok(v) => me.show(&v),
            }
        });
    }

    fn show(&self, v: &Value) {
        let jdks: Vec<Jdk> = v
            .get("jdks")
            .and_then(Value::as_array)
            .map(|a| {
                a.iter()
                    .map(|j| Jdk {
                        home: j.get("home").and_then(Value::as_str).unwrap_or_default().to_string(),
                        version: j.get("version").and_then(Value::as_str).unwrap_or_default().to_string(),
                        vendor: j.get("vendor").and_then(Value::as_str).unwrap_or_default().to_string(),
                    })
                    .collect()
            })
            .unwrap_or_default();
        let current = v.get("current").and_then(Value::as_str).unwrap_or_default().to_string();
        let items = jdks
            .iter()
            .map(|j| {
                let selected = same_path(&j.home, &current);
                ListItem {
                    title: if j.vendor.is_empty() { format!("Java {}", j.version) } else { format!("Java {} — {}", j.version, j.vendor) },
                    subtitle: Some(if selected { format!("{} (JDK du projet)", j.home) } else { j.home.clone() }),
                    icon: Some(if selected { StandardIcon::Success } else { StandardIcon::Folder }),
                    indent: 0,
                    tint: None,
                }
            })
            .collect();
        self.list.set_items(items);
        let selected = jdks.iter().position(|j| same_path(&j.home, &current));
        self.list.set_current_row(selected.or(if jdks.is_empty() { None } else { Some(0) }));
        self.info.set_text(&match (jdks.len(), current.is_empty()) {
            (0, _) => "Aucun JDK trouvé : téléchargez-en un ci-dessus.".to_string(),
            (n, true) => format!("{n} JDK trouvé(s). Le projet utilise le JDK par défaut (le plus récent ou JAVA_HOME)."),
            (n, false) => format!("{n} JDK trouvé(s). JDK du projet : {current}"),
        });
        *self.jdks.borrow_mut() = jdks;
        *self.current.borrow_mut() = current;
    }

    fn set_jdk(self: &Rc<Self>, home: &str) {
        let Some(wb) = self.workbench.upgrade() else { return };
        self.info.set_text("Application du JDK, redémarrage du serveur Java…");
        let w = Rc::downgrade(self);
        wb.run_mod_command("java.setProjectJdk", json!([{"home": home}]), move |wb, r| {
            let Some(me) = w.upgrade() else { return };
            match r {
                Err(e) => {
                    me.info.set_text(&format!("Ce dossier n'est pas un JDK : {e}"));
                }
                Ok(v) => {
                    let version = v.get("version").and_then(Value::as_str).unwrap_or_default();
                    wb.status.set_message(&if version.is_empty() { "JDK du projet : par défaut".to_string() } else { format!("JDK du projet : Java {version}") });
                    me.reload();
                }
            }
        });
    }

    fn download(self: &Rc<Self>, major: u32) {
        let Some(wb) = self.workbench.upgrade() else { return };
        self.info.set_text(&format!("Téléchargement d'Eclipse Temurin {major} (voir Sortie)…"));
        let w = Rc::downgrade(self);
        wb.run_mod_command("java.downloadJdk", json!([{"major": major}]), move |_, r| {
            let Some(me) = w.upgrade() else { return };
            match r {
                Err(e) => me.info.set_text(&format!("Téléchargement impossible : {e}")),
                Ok(v) => {
                    let home = v.get("home").and_then(Value::as_str).unwrap_or_default().to_string();
                    me.set_jdk(&home);
                }
            }
        });
    }
}

fn same_path(a: &str, b: &str) -> bool {
    if a.is_empty() || b.is_empty() {
        return false;
    }
    let (a, b) = (PathBuf::from(a), PathBuf::from(b));
    if cfg!(windows) {
        a.to_string_lossy().to_lowercase().trim_end_matches(['\\', '/']) == b.to_string_lossy().to_lowercase().trim_end_matches(['\\', '/'])
    } else {
        a == b
    }
}

impl CustomDoc for JdkForm {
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
