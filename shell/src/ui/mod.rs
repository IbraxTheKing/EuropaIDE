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
mod files;
mod language;
mod mod_views;
mod panel;
mod sidebar;
mod welcome;

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::rc::{Rc, Weak};

use nativeui::prelude::*;
use serde_json::{json, Value};

use crate::mods::{self, ModHost};
use crate::recent;
use crate::workspace::FileTree;

pub use editors::Editors;
pub use panel::Panel;
pub use code_editor::EditCommand;
pub use files::FileTemplate;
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
    base_menus: RefCell<Vec<Menu>>,
    pub(crate) core_version: String,
    /// Hôte des Mods du Core (absent si le Core n'a pas pu le créer).
    mod_host: RefCell<Option<ModHost>>,
    mod_timer: Timer,
    /// Commandes contribuées par les Mods : (id, titre, catégorie).
    mod_commands: RefCell<Vec<(String, String, String)>>,
    next_request: Cell<u64>,
    pending: RefCell<HashMap<u64, Box<dyn Fn(&Workbench, Result<Value, String>)>>>,
    lang: RefCell<language::LanguageState>,
    /// Envoi différé du texte modifié aux serveurs de langage.
    sync_timer: Timer,
    /// Contenu initial des nouveaux fichiers, par extension (voir
    /// [`Workbench::register_file_template`]).
    file_templates: RefCell<HashMap<String, FileTemplate>>,
}

impl Workbench {
    pub fn new(root: PathBuf, core_version: String) -> Rc<Self> {
        let window = MainWindow::new();
        let tree = FileTree::new(root);
        window.set_window_title(&mods::edition_name(&mods::default_mod_dirs()));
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
            base_menus: RefCell::new(Vec::new()),
            core_version,
            mod_host: RefCell::new(None),
            mod_timer: Timer::with_interval(40),
            mod_commands: RefCell::new(Vec::new()),
            next_request: Cell::new(1),
            pending: RefCell::new(HashMap::new()),
            lang: RefCell::new(language::LanguageState::default()),
            sync_timer: Timer::with_interval(language::SYNC_DELAY_MS),
            file_templates: RefCell::new(HashMap::new()),
        });
        if !cfg!(test) {
            recent::add_folder(&wb.sidebar.root());
        }
        wb.editors.set_root(&wb.sidebar.root(), &recent_others(&wb.sidebar.root()));
        wb.connect();
        wb.wire_files();
        wb.install_actions();
        wb.sidebar.refresh_tree();
        wb.refresh_status();
        wb.panel.log(&format!("EuropaIDE {} — Core {}", env!("CARGO_PKG_VERSION"), wb.core_version));
        wb.panel.log(&format!("Dossier ouvert : {}", wb.sidebar.root().display()));
        wb.start_mods();
        wb
    }

    // ── Mods ──

    /// Crée l'hôte des Mods du Core et relève ses évènements à intervalle
    /// régulier sur le thread UI.
    fn start_mods(self: &Rc<Self>) {
        let root = self.sidebar.root();
        let settings = mods::load_settings(&root);
        let config = mods::Config {
            mod_dirs: mods::default_mod_dirs(),
            disabled: mods::disabled_mods(&settings),
            workspace: root,
            settings,
        };
        let dirs: Vec<String> = config.mod_dirs.iter().map(|d| d.display().to_string()).collect();
        let Some(host) = ModHost::new(&config) else {
            self.panel.log("Hôte des Mods indisponible.");
            return;
        };
        self.panel.log(&if dirs.is_empty() { "Aucun dossier de Mods trouvé.".to_string() } else { format!("Mods : {}", dirs.join(", ")) });
        host.start();
        *self.mod_host.borrow_mut() = Some(host);
        let me = Rc::downgrade(self);
        self.mod_timer.timeout().connect(move |_| {
            if let Some(me) = me.upgrade() {
                me.pump_mods();
            }
        });
        self.mod_timer.start();
    }

    /// Arrête les Mods (à la fermeture).
    pub fn shutdown_mods(&self) {
        self.mod_timer.stop();
        self.mod_host.borrow_mut().take();
    }

    pub fn post_to_mods(&self, message: Value) {
        if let Some(h) = self.mod_host.borrow().as_ref() {
            h.post(&message);
        }
    }

    /// Exécute une commande d'un Mod ; `done` reçoit son résultat.
    pub fn run_mod_command(&self, command: &str, args: Value, done: impl Fn(&Workbench, Result<Value, String>) + 'static) {
        let id = self.next_request.get();
        self.next_request.set(id + 1);
        self.pending.borrow_mut().insert(id, Box::new(done));
        self.post_to_mods(json!({"type": "command", "command": command, "args": args, "requestId": id}));
    }

    /// Traite les évènements en attente (au plus quelques centaines par tour).
    pub fn pump_mods(self: &Rc<Self>) {
        for _ in 0..256 {
            let e = match self.mod_host.borrow().as_ref() {
                Some(h) => h.poll(),
                None => None,
            };
            let Some(e) = e else { break };
            self.on_mod_event(&e);
        }
    }

    fn on_mod_event(self: &Rc<Self>, e: &Value) {
        let text = |k: &str| e.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
        let source = text("mod");
        let short = source.rsplit('.').next().unwrap_or_default().to_string();
        match e.get("type").and_then(Value::as_str).unwrap_or_default() {
            "mods" => {
                let list = e.get("mods").and_then(Value::as_array).cloned().unwrap_or_default();
                self.sidebar.set_mods(&list);
                self.install_mod_commands(&list);
                self.on_languages_changed(&list);
            }
            "view" => {
                self.sidebar.update_view(&text("view"), e);
            }
            "status" => self.status.set_mod_item(self, e),
            "output" | "log" => {
                for line in text("text").lines() {
                    self.panel.log(&format!("[{short}] {line}"));
                }
            }
            "message" => {
                let level = text("level");
                let m = text("text");
                self.status.set_message(&m);
                self.panel.log(&format!("[{short}] {}{m}", if level == "error" { "erreur : " } else { "" }));
                if level == "error" {
                    self.panel.show_output();
                }
            }
            "progress" => {
                let done = e.get("done").and_then(Value::as_bool).unwrap_or(true);
                self.status.set_message(&if done { String::new() } else { format!("{}…", text("title")) });
            }
            "diagnostics" => self.on_diagnostics(e),
            "languageServers" => self.on_language_servers(e),
            "open" => {
                let path = PathBuf::from(text("path"));
                if path.is_file() {
                    self.open(&path);
                }
            }
            "result" => {
                let id = e.get("requestId").and_then(Value::as_u64).unwrap_or(0);
                let Some(done) = self.pending.borrow_mut().remove(&id) else { return };
                let r = match e.get("error") {
                    Some(err) => Err(err.as_str().unwrap_or("erreur").to_string()),
                    None => Ok(e.get("result").cloned().unwrap_or(Value::Null)),
                };
                done(self, r);
            }
            _ => {}
        }
    }

    /// Menu « Outils » : commandes contribuées par les Mods, par catégorie.
    fn install_mod_commands(self: &Rc<Self>, mods: &[Value]) {
        let mut cmds: Vec<(String, String, String)> = Vec::new();
        for m in mods {
            if m.get("state").and_then(Value::as_str) == Some("disabled") {
                continue;
            }
            for c in m.pointer("/contributes/commands").and_then(Value::as_array).into_iter().flatten() {
                let id = c.get("id").and_then(Value::as_str).unwrap_or_default().to_string();
                if id.is_empty() || c.get("menu").and_then(Value::as_bool) == Some(false) {
                    continue;
                }
                let title = c.get("title").and_then(Value::as_str).unwrap_or(&id).to_string();
                let category = c.get("category").and_then(Value::as_str).unwrap_or("Mods").to_string();
                cmds.push((id, title, category));
            }
        }
        if *self.mod_commands.borrow() == cmds {
            return;
        }
        let mut categories: Vec<(String, Menu)> = Vec::new();
        for (id, title, category) in &cmds {
            let me = Rc::downgrade(self);
            let cmd = id.clone();
            let a = self.action(&format!("mod.{id}"), title, None, move |w| {
                let _ = &me;
                w.run_mod_command(&cmd, json!([]), |w, r| {
                    if let Err(e) = r {
                        w.status.set_message(&e);
                        w.panel.log(&e);
                    }
                });
            });
            match categories.iter_mut().find(|(c, _)| c == category) {
                Some((_, m)) => *m = m.clone().action(&a),
                None => categories.push((category.clone(), Menu::new(category).action(&a))),
            }
        }
        let mut tools = Menu::new("Outils");
        for (_, m) in categories {
            tools = tools.submenu(m);
        }
        let mut menus = self.base_menus.borrow().clone();
        if !cmds.is_empty() {
            // Avant le menu Aide.
            let at = menus.len().saturating_sub(1);
            menus.insert(at, tools);
        }
        self.window.set_menu_bar(&menus);
        *self.mod_commands.borrow_mut() = cmds;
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
                me.show_mark_at_cursor();
            }
        });
        let me = Rc::downgrade(self);
        self.editors.message.connect(move |m| {
            if let Some(me) = me.upgrade() {
                me.status.set_message(m);
                me.panel.log(m);
            }
        });
        let me = Rc::downgrade(self);
        self.sidebar.view_action.connect(move |a| {
            if let Some(me) = me.upgrade() {
                me.post_to_mods(json!({"type": "viewAction", "view": a.view, "item": a.item, "action": a.action, "value": a.value}));
            }
        });
        let me = Rc::downgrade(self);
        self.sidebar.view_opened.connect(move |v| {
            if let Some(me) = me.upgrade() {
                me.post_to_mods(json!({"type": "viewOpened", "view": v}));
            }
        });
        let me = Rc::downgrade(self);
        self.sidebar.mod_enabled.connect(move |(id, on)| {
            if let Some(me) = me.upgrade() {
                me.post_to_mods(json!({"type": if *on { "enable" } else { "disable" }, "id": id}));
            }
        });
        self.wire_language();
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

    /// Déclenche l'action d'id `id` (page d'accueil, palette…).
    pub fn trigger_action(&self, id: &str) {
        let a = self.actions.borrow().iter().find(|a| a.id() == id).cloned();
        if let Some(a) = a {
            a.trigger();
        }
    }

    fn edit_command(&self, c: EditCommand) {
        if let Some(e) = self.editors.current_editor() {
            e.run_edit_command(c);
        }
    }

    fn install_actions(self: &Rc<Self>) {
        let me = Rc::downgrade(self);
        let weak = move || me.upgrade();
        let w2 = weak.clone();
        let new_file = self.action("file.new", "Nouveau fichier…", Some("Primary+N"), move |w| {
            if let Some(me) = w2() {
                me.prompt_new_file(&w.new_item_dir());
            }
        });
        let w2 = weak.clone();
        let new_folder = self.action("file.new_folder", "Nouveau dossier…", None, move |w| {
            if let Some(me) = w2() {
                me.prompt_new_folder(&w.new_item_dir());
            }
        });
        let w2 = weak.clone();
        let open_file = self.action("file.open", "Ouvrir un fichier…", Some("Primary+O"), move |_| {
            if let Some(me) = w2() {
                me.open_file_dialog();
            }
        });
        let w2 = weak.clone();
        let open_folder = self.action("file.open_folder", "Ouvrir un dossier…", Some("Primary+Alt+O"), move |_| {
            if let Some(me) = w2() {
                me.open_folder_dialog();
            }
        });
        let mut recent_menu = Menu::new("Ouvrir récent");
        for (n, dir) in recent_others(&self.sidebar.root()).into_iter().take(8).enumerate() {
            let w2 = weak.clone();
            let title = dir.display().to_string();
            let a = self.action(&format!("file.recent.{n}"), &title, None, move |_| {
                if let Some(me) = w2() {
                    me.open_folder(&dir);
                }
            });
            recent_menu = recent_menu.action(&a);
        }
        let w2 = weak.clone();
        let rename = self.action("file.rename", "Renommer…", Some("F2"), move |w| {
            if let (Some(me), Some(p)) = (w2(), w.sidebar.focused().or_else(|| w.editors.current_path())) {
                me.prompt_rename(&p);
            }
        });
        let w2 = weak.clone();
        let delete = self.action("file.delete", "Mettre à la corbeille", None, move |w| {
            if let (Some(me), Some(p)) = (w2(), w.sidebar.focused().or_else(|| w.editors.current_path())) {
                me.confirm_delete(&p);
            }
        });
        let reveal = self.action("file.reveal", sidebar::reveal_label(), None, |w| {
            if let Some(p) = w.editors.current_path().or_else(|| w.sidebar.focused()) {
                if let Err(e) = nativeui::system::reveal_in_file_manager(&p) {
                    w.show_error("Impossible d'afficher l'élément", &e);
                }
            }
        });
        let w2 = weak.clone();
        let welcome = self.action("help.welcome", "Page d'accueil", None, move |_| {
            if let Some(me) = w2() {
                me.editors.show_welcome();
            }
        });
        let undo = self.action("edit.undo", "Annuler", None, |w| w.edit_command(EditCommand::Undo));
        let redo = self.action("edit.redo", "Rétablir", None, |w| w.edit_command(EditCommand::Redo));
        let cut = self.action("edit.cut", "Couper", None, |w| w.edit_command(EditCommand::Cut));
        let copy = self.action("edit.copy", "Copier", None, |w| w.edit_command(EditCommand::Copy));
        let paste = self.action("edit.paste", "Coller", None, |w| w.edit_command(EditCommand::Paste));
        let select_all = self.action("edit.select_all", "Tout sélectionner", None, |w| w.edit_command(EditCommand::SelectAll));
        let save = self.action("file.save", "Enregistrer", Some("Primary+S"), |w| w.editors.save_current());
        let save_all = self.action("file.save_all", "Tout enregistrer", Some("Primary+Alt+S"), |w| w.editors.save_all());
        let w2 = weak.clone();
        let close = self.action("file.close", "Fermer l'éditeur", Some("Primary+W"), move |_| {
            if let Some(me) = w2() {
                me.editors.close_current();
            }
        });
        let w2 = weak.clone();
        let quit = self.action("app.quit", "Quitter", Some("Primary+Q"), move |_| {
            if let Some(me) = w2() {
                me.request_quit();
            }
        });

        let format = self.action("edit.format", "Mettre en forme le document", Some("Shift+Alt+F"), |w| w.format_document());
        let find = self.action("edit.find_in_files", "Rechercher dans les fichiers", Some("Primary+Shift+F"), |w| w.show_view(View::Search));

        let explorer = self.action("view.explorer", "Explorateur", Some("Primary+Shift+E"), |w| w.show_view(View::Explorer));
        let search = self.action("view.search", "Recherche", None, |w| w.show_view(View::Search));
        let scm = self.action("view.scm", "Contrôle de code source", Some("Primary+Shift+G"), |w| w.show_view(View::SourceControl));
        let run_view = self.action("view.run", "Exécution et débogage", Some("Primary+Shift+D"), |w| w.show_view(View::Run));
        let mods = self.action("view.mods", "Mods", Some("Primary+Shift+X"), |w| w.show_view(View::Mods));
        let sidebar = self.action("view.sidebar", "Afficher ou masquer la barre latérale", Some("Primary+B"), |w| w.toggle_sidebar());
        let panel = self.action("view.panel", "Afficher ou masquer le panneau", Some("Primary+J"), |w| w.toggle_panel());
        let problems = self.action("view.problems", "Problèmes", Some("Primary+Shift+M"), |w| {
            if !w.panel.is_visible() {
                w.toggle_panel();
            }
            w.panel.show_problems();
        });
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

        let menus = vec![
            Menu::new("Fichier")
                .action(&new_file)
                .action(&new_folder)
                .separator()
                .action(&open_file)
                .action(&open_folder)
                .submenu(recent_menu)
                .separator()
                .action(&save)
                .action(&save_all)
                .separator()
                .action(&rename)
                .action(&delete)
                .action(&reveal)
                .separator()
                .action(&close)
                .separator()
                .action(&quit),
            Menu::new("Édition")
                .action(&undo)
                .action(&redo)
                .separator()
                .action(&cut)
                .action(&copy)
                .action(&paste)
                .action(&select_all)
                .separator()
                .action(&format)
                .separator()
                .action(&find),
            Menu::new("Affichage")
                .action(&explorer)
                .action(&search)
                .action(&scm)
                .action(&run_view)
                .action(&mods)
                .separator()
                .action(&sidebar)
                .action(&panel)
                .action(&problems)
                .separator()
                .action(&refresh),
            Menu::new("Exécuter").action(&start).action(&start_nodebug).separator().action(&build),
            Menu::new("Aide").action(&welcome).action(&about),
        ];
        self.window.set_menu_bar(&menus);
        *self.base_menus.borrow_mut() = menus;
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

/// Dossiers récents, sans le dossier ouvert.
fn recent_others(root: &Path) -> Vec<PathBuf> {
    if cfg!(test) {
        return Vec::new();
    }
    recent::folders().into_iter().filter(|p| p != root).collect()
}

// ── Barre d'état ────────────────────────────────────────────────────────

/// Barre d'état : branche, message, langage, encodage, fin de ligne, Core.
pub struct StatusBar {
    root: HBoxLayout,
    branch_box: HBoxLayout,
    branch: Label,
    /// Éléments posés par les Mods (branche Git, conteneurs…), par id.
    mod_box: HBoxLayout,
    mod_items: RefCell<Vec<(String, PushButton)>>,
    message: Label,
    position: Label,
    language: Label,
    encoding: Label,
    eol: Label,
    core: Label,
    mod_commands: RefCell<HashMap<String, String>>,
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
        let mod_box = HBoxLayout::with_spacing(4);
        root.add_widget(&left);
        root.add_widget(&mod_box);
        root.add_widget(&message);
        root.add_stretch();
        for l in [&position, &language, &encoding, &eol, &core] {
            root.add_widget(l);
        }
        Self {
            root,
            branch_box: left,
            branch,
            mod_box,
            mod_items: RefCell::new(Vec::new()),
            message,
            position,
            language,
            encoding,
            eol,
            core,
            mod_commands: RefCell::new(HashMap::new()),
        }
    }

    /// Élément de la barre d'état posé par un Mod : `{id, text, tooltip,
    /// icon, command}` ; un texte vide le retire. L'élément « git.branch »
    /// remplace l'affichage intégré de la branche.
    fn set_mod_item(&self, wb: &Rc<Workbench>, e: &Value) {
        let id = e.get("id").and_then(Value::as_str).unwrap_or_default().to_string();
        let text = e.get("text").and_then(Value::as_str).unwrap_or_default().to_string();
        if id.is_empty() {
            return;
        }
        let mut items = self.mod_items.borrow_mut();
        let existing = items.iter().position(|(i, _)| *i == id);
        if text.is_empty() {
            if let Some(i) = existing {
                let (_, b) = items.remove(i);
                self.mod_box.remove_widget(&b);
                b.delete_later();
            }
            if id == "git.branch" {
                self.branch_box.set_visible(true);
            }
            return;
        }
        let button = match existing {
            Some(i) => items[i].1.clone(),
            None => {
                let b = PushButton::new("");
                b.set_style(ButtonStyle::Flat);
                self.mod_box.add_widget(&b);
                let me = Rc::downgrade(wb);
                let item_id = id.clone();
                b.clicked().connect(move |_| {
                    let Some(me) = me.upgrade() else { return };
                    let command = me.status.mod_commands.borrow().get(&item_id).cloned();
                    if let Some(c) = command {
                        me.run_mod_command(&c, json!([]), |w, r| {
                            if let Err(e) = r {
                                w.status.set_message(&e);
                            }
                        });
                    }
                });
                items.push((id.clone(), b.clone()));
                b
            }
        };
        match e.get("icon").and_then(Value::as_str).and_then(mod_views::icon) {
            Some(i) => button.set_icon(i),
            None => {}
        }
        button.set_text(text);
        button.set_tool_tip(e.get("tooltip").and_then(Value::as_str).unwrap_or_default());
        let command = e.get("command").and_then(Value::as_str).unwrap_or_default().to_string();
        self.mod_commands.borrow_mut().insert(id.clone(), command);
        if id == "git.branch" {
            self.branch_box.set_visible(false);
        }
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
