//! Page d'accueil : démarrer (nouveau fichier, ouvrir), dossiers récents et
//! raccourcis principaux.
//!
//! ```text
//!            ◆  EuropaIDE
//!               IDE natif, modulaire et open source
//!
//!   DÉMARRER                      RÉCENTS
//!   ▢ Nouveau fichier…            ▣ EuropaIDE   ~/src
//!   ▢ Ouvrir un fichier…          ▣ nativeui    ~/src
//!   ▢ Ouvrir un dossier…
//!
//!   RACCOURCIS
//!   Ctrl+P  Aller au fichier …
//! ```

use std::path::{Path, PathBuf};
use std::rc::Rc;

use nativeui::prelude::*;

use super::editors::keys_for_os;

pub struct Welcome {
    pub root: VBoxLayout,
    recent: VBoxLayout,
    /// Id d'action du workbench (« file.new »…) ou « recent:<dossier> ».
    pub command: Signal<String>,
}

const START: [(StandardIcon, &str, &str); 4] = [
    (StandardIcon::Add, "Nouveau projet…", "project.new"),
    (StandardIcon::Page, "Nouveau fichier…", "file.new"),
    (StandardIcon::Document, "Ouvrir un fichier…", "file.open"),
    (StandardIcon::FolderOpen, "Ouvrir un dossier…", "file.open_folder"),
];

const SHORTCUTS: [(&str, &str); 14] = [
    ("Ctrl+N", "Nouveau fichier"),
    ("Ctrl+O", "Ouvrir un fichier"),
    ("Ctrl+S", "Enregistrer"),
    ("Ctrl+W", "Fermer l'éditeur"),
    ("Ctrl+F", "Rechercher (Ctrl+H : remplacer)"),
    ("Ctrl+Maj+F", "Rechercher dans les fichiers"),
    ("Ctrl+D", "Curseur sur l'occurrence suivante"),
    ("Ctrl+G", "Aller à la ligne"),
    ("Ctrl+-", "Replier le bloc (Ctrl+= : déplier)"),
    ("Alt+↑", "Déplacer la ligne"),
    ("Ctrl+Maj+P", "Palette de commandes"),
    ("Ctrl+,", "Paramètres"),
    ("Ctrl+B", "Barre latérale"),
    ("Ctrl+J", "Panneau du bas"),
];

impl Welcome {
    pub fn new() -> Rc<Self> {
        // Page entière (fond du thème, `#welcome`), contenu centré.
        let page = VBoxLayout::new();
        page.set_object_name("welcome");
        let root = VBoxLayout::with_spacing(28);
        root.set_alignment(Align::Center, Align::Center);
        root.set_contents_margins(40, 32, 40, 32);
        page.add_widget(&root);

        // En-tête.
        let head = HBoxLayout::with_spacing(16);
        head.add_widget(&Icon::sized(StandardIcon::Code, 56));
        let titles = VBoxLayout::with_spacing(2);
        titles.add_widget(&Label::styled(&crate::mods::edition_name(&crate::mods::default_mod_dirs()), TextStyle::LargeTitle));
        let sub = Label::new("IDE natif, modulaire et open source");
        sub.set_tone(Tone::Dim);
        titles.add_widget(&sub);
        head.add_widget(&titles);
        root.add_widget(&head);

        let columns = HBoxLayout::with_spacing(56);
        let start = section("Démarrer");
        let command: Signal<String> = Signal::new();
        for (icon, label, id) in START {
            let b = link(icon, label);
            let (c, id) = (command.clone(), id.to_string());
            b.clicked().connect(move |_| c.emit(&id));
            start.add_widget(&b);
        }
        columns.add_widget(&start);
        let recent_section = section("Récents");
        recent_section.set_minimum_size(260, -1);
        let recent = VBoxLayout::with_spacing(4);
        recent_section.add_widget(&recent);
        columns.add_widget(&recent_section);
        root.add_widget(&columns);

        let keys = section("Raccourcis");
        let grid = GridLayout::new();
        grid.set_horizontal_spacing(28);
        grid.set_vertical_spacing(6);
        for (n, (k, what)) in SHORTCUTS.iter().enumerate() {
            let row = HBoxLayout::with_spacing(10);
            let key = Label::styled(&keys_for_os(k), TextStyle::Monospace);
            key.set_fixed_width(96);
            key.set_tone(Tone::Dim);
            row.add_widget(&key);
            row.add_widget(&Label::new(what));
            grid.add_widget(&row, (n / 2) as i32, (n % 2) as i32);
        }
        keys.add_widget(&grid);
        root.add_widget(&keys);

        let me = Rc::new(Self { root: page, recent, command });
        me.set_recent(&[]);
        me
    }

    /// Dossiers récents (le plus récent d'abord).
    pub fn set_recent(&self, folders: &[PathBuf]) {
        self.recent.clear();
        if folders.is_empty() {
            let l = Label::new("Aucun dossier récent");
            l.set_tone(Tone::Dim);
            self.recent.add_widget(&l);
            return;
        }
        for f in folders.iter().take(6) {
            let row = HBoxLayout::with_spacing(8);
            let b = link(StandardIcon::Folder, &name_of(f));
            b.set_tool_tip(&f.display().to_string());
            let (c, id) = (self.command.clone(), format!("recent:{}", f.display()));
            b.clicked().connect(move |_| c.emit(&id));
            row.add_widget(&b);
            let parent = Label::styled(&short_parent(f), TextStyle::Caption);
            parent.set_tone(Tone::Dim);
            row.add_widget(&parent);
            self.recent.add_widget(&row);
        }
    }
}

fn section(title: &str) -> VBoxLayout {
    let v = VBoxLayout::with_spacing(4);
    let h = Label::styled(&title.to_uppercase(), TextStyle::Caption);
    h.set_tone(Tone::Dim);
    h.set_contents_margins(0, 0, 0, 4);
    v.add_widget(&h);
    v
}

/// Bouton plat à icône, aligné à gauche (lien de la page d'accueil).
fn link(icon: StandardIcon, label: &str) -> PushButton {
    let b = PushButton::with_icon(icon, label);
    b.set_style(ButtonStyle::Flat);
    b.set_alignment(Align::Start, Align::Center);
    b
}

fn name_of(p: &Path) -> String {
    p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_else(|| p.display().to_string())
}

/// Dossier parent, avec « ~ » pour le dossier personnel.
fn short_parent(p: &Path) -> String {
    let parent = p.parent().unwrap_or(p).display().to_string();
    let home = std::env::var("HOME").or_else(|_| std::env::var("USERPROFILE")).unwrap_or_default();
    if !home.is_empty() && parent.starts_with(&home) {
        format!("~{}", &parent[home.len()..])
    } else {
        parent
    }
}
