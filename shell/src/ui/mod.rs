//! Fenêtre principale d'EuropaIDE (« workbench »).
//!
//! ```text
//! ┌ barre de titre native : EuropaIDE — dossier · Construire · Exécuter · ☰ ┐
//! ├────────────┬──────────────────────────────────────────────────────────┤
//! │ ▣ ⌕ ⑂ ▷ ⧉  │ main.rs ●  CMakeLists.txt ×                              │
//! │ EXPLORATEUR│                                                          │
//! │ ▸ core     │   éditeur                                                │
//! │ ▾ shell    │                                                          │
//! │   main.rs  ├──────────────────────────────────────────────────────────┤
//! │            │ Problèmes · Sortie · Terminal                            │
//! ├────────────┴──────────────────────────────────────────────────────────┤
//! │ ⑂ main                               Rust · UTF-8 · LF · Core 0.1.0     │
//! └───────────────────────────────────────────────────────────────────────┘
//! ```
//!
//! Chaque élément est un widget natif de l'OS (NativeUI) : volets
//! `GtkPaned`/`NSSplitView`/grille WinUI, onglets `AdwTabBar`/`TabView`,
//! menus selon la convention de la plateforme.

mod code_editor;
mod editors;
mod panel;
mod sidebar;

use std::cell::{Cell, RefCell};
use std::path::{Path, PathBuf};
use std::rc::{Rc, Weak};

use nativeui::prelude::*;

use crate::workspace::FileTree;

pub use editors::Editors;
pub use panel::Panel;
pub use sidebar::{Sidebar, View};

/// Largeur de la barre latérale et hauteur du panneau du bas, par défaut.
const SIDEBAR_WIDTH: i32 = 280;
const PANEL_HEIGHT: i32 = 200;

pub struct Workbench {
    pub window: MainWindow,
    pub(crate) sidebar: Rc<Sidebar>,
    pub(crate) editors: Rc<Editors>,
    pub(crate) panel: Rc<Panel>,
    pub(crate) status: StatusBar,
    side_split: Splitter,
    panel_split: Splitter,
    side_width: Cell<i32>,
    panel_height: Cell<i32>,
    actions: RefCell<Vec<Action>>,
    pub(crate) core_version: String,
}

impl Workbench {
    pub fn new(root: PathBuf, core_version: String) -> Rc<Self> {
        let window = MainWindow::new();
        let tree = FileTree::new(root);
        window.set_window_title("EuropaIDE");
        window.set_subtitle(&tree.root_name());
        window.resize(1280, 820);
        window.set_minimum_window_size(640, 420);

        let sidebar = Rc::new(Sidebar::new(tree));
        sidebar::wire(&sidebar);
        let editors = Editors::new();
        let panel = Rc::new(Panel::new());
        panel.wire();
        let status = StatusBar::new();

        // Éditeurs au-dessus du panneau du bas (qui garde sa hauteur).
        let panel_split = Splitter::new(Orientation::Vertical);
        panel_split.set_start(&editors.tabs);
        panel_split.set_end(&panel.root);
        panel_split.set_keep(SplitPane::End);
        panel_split.set_position(PANEL_HEIGHT);
        panel_split.set_vexpand(true);
        panel_split.set_hexpand(true);

        // Barre latérale à gauche (qui garde sa largeur).
        let side_split = Splitter::new(Orientation::Horizontal);
        side_split.set_start(&sidebar.root);
        side_split.set_end(&panel_split);
        side_split.set_keep(SplitPane::Start);
        side_split.set_position(SIDEBAR_WIDTH);
        side_split.set_vexpand(true);
        side_split.set_hexpand(true);

        let root = VBoxLayout::with_spacing(0);
        root.add_widget(&side_split);
        root.add_widget(&Separator::new());
        root.add_widget(&status.root);
        window.set_central_widget(&root);

        let wb = Rc::new(Self {
            window,
            sidebar,
            editors,
            panel,
            status,
            side_split,
            panel_split,
            side_width: Cell::new(SIDEBAR_WIDTH),
            panel_height: Cell::new(PANEL_HEIGHT),
            actions: RefCell::new(Vec::new()),
            core_version,
        });
        wb.connect();
        wb.install_actions();
        wb.sidebar.refresh_tree();
        wb.refresh_status();
        wb.panel.log(&format!("EuropaIDE {} — Core {}", env!("CARGO_PKG_VERSION"), wb.core_version));
        wb.panel.log(&format!("Dossier ouvert : {}", wb.sidebar.root().display()));
        wb
    }

    fn connect(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        self.sidebar.file_activated.connect(move |path| {
            if let Some(me) = me.upgrade() {
                me.open(path);
            }
        });
        let me = Rc::downgrade(self);
        self.editors.changed.connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.refresh_status();
            }
        });
        let me = Rc::downgrade(self);
        self.editors.cursor_moved.connect(move |pos| {
            if let Some(me) = me.upgrade() {
                me.status.set_position(*pos);
            }
        });
        let me = Rc::downgrade(self);
        self.editors.message.connect(move |m| {
            if let Some(me) = me.upgrade() {
                me.status.set_message(m);
                me.panel.log(m);
            }
        });
        let w = self.clone_weak();
        self.side_split.moved().connect(move |px| {
            if let (Some(me), true) = (w.upgrade(), *px > 0) {
                me.side_width.set(*px);
            }
        });
        let w = self.clone_weak();
        self.panel_split.moved().connect(move |px| {
            if let (Some(me), true) = (w.upgrade(), *px > 0) {
                me.panel_height.set(*px);
            }
        });
    }

    fn clone_weak(self: &Rc<Self>) -> Weak<Self> {
        Rc::downgrade(self)
    }

    pub fn open(&self, path: &Path) {
        self.editors.open(path);
        self.sidebar.reveal(path);
        self.refresh_status();
    }

    fn refresh_status(&self) {
        self.status.update(self.sidebar.branch().as_deref(), self.editors.current_info().as_ref(), &self.core_version);
    }

    // ── Volets ──

    pub fn toggle_sidebar(&self) {
        let visible = !self.sidebar.is_visible();
        self.sidebar.set_visible(visible);
        self.side_split.set_position(if visible { self.side_width.get() } else { 0 });
    }

    pub fn toggle_panel(&self) {
        let visible = !self.panel.is_visible();
        self.panel.set_visible(visible);
        self.panel_split.set_position(if visible { self.panel_height.get() } else { 0 });
    }

    pub fn show_view(&self, v: View) {
        if !self.sidebar.is_visible() {
            self.toggle_sidebar();
        }
        self.sidebar.show(v);
    }

    // ── Actions et menus ──

    fn action(self: &Rc<Self>, id: &str, title: &str, shortcut: Option<&str>, f: impl Fn(&Workbench) + 'static) -> Action {
        let mut a = Action::new(id, title);
        if let Some(s) = shortcut {
            a = a.with_shortcut(s);
        }
        let me = Rc::downgrade(self);
        a.triggered().connect(move |_| {
            if let Some(me) = me.upgrade() {
                f(&me);
            }
        });
        self.actions.borrow_mut().push(a.clone());
        a
    }

    fn install_actions(self: &Rc<Self>) {
        let save = self.action("file.save", "Enregistrer", Some("Primary+S"), |w| w.editors.save_current());
        let save_all = self.action("file.save_all", "Tout enregistrer", Some("Primary+Alt+S"), |w| w.editors.save_all());
        let close = self.action("file.close", "Fermer l'éditeur", Some("Primary+W"), |w| w.editors.close_current());
        let quit = self.action("app.quit", "Quitter", Some("Primary+Q"), |_| {
            if let Some(app) = Application::instance() {
                app.quit();
            }
        });

        let find = self.action("edit.find_in_files", "Rechercher dans les fichiers", Some("Primary+Shift+F"), |w| w.show_view(View::Search));

        let explorer = self.action("view.explorer", "Explorateur", Some("Primary+Shift+E"), |w| w.show_view(View::Explorer));
        let search = self.action("view.search", "Recherche", None, |w| w.show_view(View::Search));
        let scm = self.action("view.scm", "Contrôle de code source", Some("Primary+Shift+G"), |w| w.show_view(View::SourceControl));
        let run_view = self.action("view.run", "Exécution et débogage", Some("Primary+Shift+D"), |w| w.show_view(View::Run));
        let mods = self.action("view.mods", "Mods", Some("Primary+Shift+X"), |w| w.show_view(View::Mods));
        let sidebar = self.action("view.sidebar", "Afficher ou masquer la barre latérale", Some("Primary+B"), |w| w.toggle_sidebar());
        let panel = self.action("view.panel", "Afficher ou masquer le panneau", Some("Primary+J"), |w| w.toggle_panel());
        let refresh = self.action("view.refresh", "Actualiser l'explorateur", None, |w| w.sidebar.refresh_tree());

        // Construire et exécuter : fournis par les Mods de langage (phase 2).
        let build = self.action("run.build", "Construire", Some("Primary+Shift+B"), |_| {}).with_icon(StandardIcon::Build);
        let start = self.action("run.start", "Démarrer le débogage", Some("F5"), |_| {}).with_icon(StandardIcon::Play);
        let start_nodebug = self.action("run.start_nodebug", "Exécuter sans débogage", Some("Primary+F5"), |_| {});

        let about = self.action("help.about", "À propos d'EuropaIDE", None, |w| {
            let m = format!("EuropaIDE {} — Core {} — licence MIT", env!("CARGO_PKG_VERSION"), w.core_version);
            w.status.set_message(&m);
            w.panel.log(&m);
            w.panel.show_output();
        });

        self.window.set_menu_bar(&[
            Menu::new("Fichier").action(&save).action(&save_all).separator().action(&close).separator().action(&quit),
            Menu::new("Édition").action(&find),
            Menu::new("Affichage")
                .action(&explorer)
                .action(&search)
                .action(&scm)
                .action(&run_view)
                .action(&mods)
                .separator()
                .action(&sidebar)
                .action(&panel)
                .separator()
                .action(&refresh),
            Menu::new("Exécuter").action(&start).action(&start_nodebug).separator().action(&build),
            Menu::new("Aide").action(&about),
        ]);
        self.window.add_action(&build);
        self.window.add_action(&start);
        for id in ["run.build", "run.start", "run.start_nodebug"] {
            self.window.set_action_enabled(id, false);
        }
        self.window.enable_search("Aller au fichier…");
        let me = Rc::downgrade(self);
        self.window.search_changed().connect(move |q| {
            if let Some(me) = me.upgrade() {
                me.sidebar.filter(q);
            }
        });
    }

    pub fn show(&self) {
        self.window.show();
    }
}

// ── Barre d'état ────────────────────────────────────────────────────────

/// Barre d'état : branche, message, langage, encodage, fin de ligne, Core.
pub struct StatusBar {
    root: HBoxLayout,
    branch: Label,
    message: Label,
    position: Label,
    language: Label,
    encoding: Label,
    eol: Label,
    core: Label,
}

/// Ce que la barre d'état montre du document courant.
pub struct DocInfo {
    pub language: &'static str,
    pub line_ending: &'static str,
    pub lines: usize,
}

impl StatusBar {
    fn new() -> Self {
        let root = HBoxLayout::with_spacing(16);
        root.set_contents_margins(10, 3, 10, 3);
        let branch_icon = Icon::sized(StandardIcon::Branch, 14);
        let branch = Label::styled("", TextStyle::Caption);
        let message = Label::styled("", TextStyle::Caption);
        message.set_tone(Tone::Dim);
        let position = Label::styled("", TextStyle::Caption);
        let language = Label::styled("", TextStyle::Caption);
        let encoding = Label::styled("UTF-8", TextStyle::Caption);
        let eol = Label::styled("", TextStyle::Caption);
        let core = Label::styled("", TextStyle::Caption);
        core.set_tone(Tone::Dim);
        let left = HBoxLayout::with_spacing(6);
        left.add_widget(&branch_icon);
        left.add_widget(&branch);
        root.add_widget(&left);
        root.add_widget(&message);
        root.add_stretch();
        for l in [&position, &language, &encoding, &eol, &core] {
            root.add_widget(l);
        }
        Self { root, branch, message, position, language, encoding, eol, core }
    }

    fn update(&self, branch: Option<&str>, doc: Option<&DocInfo>, core: &str) {
        self.branch.set_text(branch.unwrap_or("aucun dépôt Git"));
        match doc {
            Some(d) => {
                self.language.set_text(d.language);
                self.eol.set_text(d.line_ending);
                self.encoding.set_visible(true);
                self.language.set_tool_tip(&format!("{} lignes", d.lines));
            }
            None => {
                self.language.set_text("");
                self.eol.set_text("");
                self.encoding.set_visible(false);
            }
        }
        self.core.set_text(format!("Core {core}"));
    }

    /// Position du curseur (ligne, colonne), masquée sans éditeur.
    pub fn set_position(&self, pos: Option<(usize, usize)>) {
        match pos {
            Some((l, c)) => self.position.set_text(format!("Ligne {l}, colonne {c}")),
            None => self.position.set_text(""),
        }
    }

    pub fn set_message(&self, m: &str) {
        self.message.set_text(m);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::{headless_app, TempDir};
    use nativeui_platform::{Mutation, Prop, UiEvent};

    #[test]
    fn workbench_opens_saves_and_toggles_panes() {
        let (_app, b) = headless_app();
        let d = TempDir::new();
        std::fs::create_dir_all(d.0.join("src")).unwrap();
        let file = d.0.join("src/lib.rs");
        std::fs::write(&file, "pub fn f() {}\n").unwrap();

        let wb = Workbench::new(d.0.clone(), "0.1.0".into());
        let log = b.take_log();
        // Menus installés, avec raccourci d'enregistrement.
        let menus = log.iter().rev().find_map(|m| match m {
            Mutation::Set { prop: Prop::MenuBar(m), .. } => Some(m.clone()),
            _ => None,
        });
        assert_eq!(menus.expect("menus").len(), 5);

        wb.open(&file);
        assert_eq!(wb.editors.tabs.count(), 2);
        // L'explorateur a déplié « src » pour montrer le fichier.
        assert!(wb.sidebar.root().join("src").is_dir());

        b.fire(UiEvent::ActionTriggered(wb.window.widget_id(), "view.sidebar".into()));
        assert!(!wb.sidebar.is_visible());
        b.fire(UiEvent::ActionTriggered(wb.window.widget_id(), "view.sidebar".into()));
        assert!(wb.sidebar.is_visible());
        b.fire(UiEvent::ActionTriggered(wb.window.widget_id(), "view.panel".into()));
        assert!(!wb.panel.is_visible());

        b.fire(UiEvent::ActionTriggered(wb.window.widget_id(), "file.save".into()));
        assert_eq!(std::fs::read_to_string(&file).unwrap(), "pub fn f() {}\n");
    }
}
